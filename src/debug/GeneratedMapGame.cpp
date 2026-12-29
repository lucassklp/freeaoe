#include "GeneratedMapGame.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <genie/dat/Unit.h>
#include <genie/dat/Civ.h>

#include "core/Constants.h"
#include "core/Logger.h"
#include "global/Config.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"
#include "render/GraphicRender.h"
#include "resource/Sprite.h"
#include "resource/DataManager.h"

namespace {

// Terrain ids (AoC data)
enum Terrain : int {
    Grass = 0,
    Dirt3 = 3,
    Dirt = 6,
    Grass3 = 9,
    Forest = 10,
    Dirt2 = 11,
    Grass2 = 12,
};

// Unit ids that have graphics in the AoC trial data
enum Ids : int {
    TownCenter = 109,
    MaleVillager = 83,
    FemaleVillager = 293,
    EagleScout = 751,
    StoneWall = 117,
    GateAlongX = 490, // stone gate, 4 tiles along x (the data's GTBX)
    GateAlongY = 487, // stone gate, 4 tiles along y (the data's GTAX)

    GoldMine = 66,
    StoneMine = 102,
    ForageBush = 59,
    Turkey = 833,
    Boar = 48,
    Deer = 65,
    ForestTree = 411,
    OakTree = 349,
};

constexpr float TwoPi = 6.28318530718f;

int footprint(const int unitId)
{
    return (unitId == TownCenter || unitId == GateAlongX || unitId == GateAlongY) ? 4 : 1;
}

bool isStaticObject(const int unitId)
{
    switch (unitId) {
    case TownCenter:
    case StoneWall:
    case GateAlongX:
    case GateAlongY:
    case GoldMine:
    case StoneMine:
    case ForageBush:
    case ForestTree:
    case OakTree:
        return true;
    default:
        return false;
    }
}

} // namespace

GeneratedMapGame::GeneratedMapGame(const MapPtr &map, const std::shared_ptr<UnitManager> &unitManager, const Style style) :
    m_map(map),
    m_unitManager(unitManager),
    m_style(style)
{
    Config &config = Config::Inst();

    if (config.isOptionSet(Config::MapSeed)) {
        try {
            m_seed = uint32_t(std::stoul(config.getValue(Config::MapSeed)));
        } catch (const std::exception &) {
            WARN << "Invalid map seed" << config.getValue(Config::MapSeed);
            m_seed = std::random_device{}();
        }
    } else {
        m_seed = std::random_device{}();
    }

    if (config.isOptionSet(Config::TeamSize)) {
        try {
            m_teamSize = std::clamp(std::stoi(config.getValue(Config::TeamSize)), 1, 4);
        } catch (const std::exception &) {
            WARN << "Invalid team size" << config.getValue(Config::TeamSize);
        }
    }

    // Bigger teams need more room
    static const int defaultSizes[] = { 168, 192, 216, 240 };
    m_size = defaultSizes[m_teamSize - 1];

    if (config.isOptionSet(Config::MapSize)) {
        try {
            m_size = std::stoi(config.getValue(Config::MapSize));
        } catch (const std::exception &) {
            WARN << "Invalid map size" << config.getValue(Config::MapSize);
        }
    }

    if (m_style == Style::Arena && m_teamSize > 1) {
        WARN << "Arena only supports one player per team, generating arabia instead";
        m_style = Style::Arabia;
    }

    m_baseX.assign(m_teamSize * 2, 0);
    m_baseY.assign(m_teamSize * 2, 0);
    m_size = std::clamp(m_size, 72, 240);
    m_size -= m_size % 2; // even size, so no tile is its own mirror

    m_rng.seed(m_seed);

    std::cout << "Generating " << (m_style == Style::Arabia ? "arabia" : "arena")
              << " map, size " << m_size << ", seed " << m_seed
              << ", " << m_teamSize << "x" << m_teamSize << std::endl;
}

//////////////////////////////////////////////////////////////////////////////
// Helpers

float GeneratedMapGame::distanceToBase(const float x, const float y, const int player) const
{
    return std::hypot(x - m_baseX[player], y - m_baseY[player]);
}

float GeneratedMapGame::distanceToNearestBase(const float x, const float y) const
{
    float nearest = std::numeric_limits<float>::max();
    for (size_t base = 0; base < m_baseX.size(); base++) {
        nearest = std::min(nearest, distanceToBase(x, y, int(base)));
    }
    return nearest;
}

float GeneratedMapGame::distanceToNearestOtherBase(const float x, const float y, const int base) const
{
    float nearest = std::numeric_limits<float>::max();
    for (size_t other = 0; other < m_baseX.size(); other++) {
        if (int(other) != base) {
            nearest = std::min(nearest, distanceToBase(x, y, int(other)));
        }
    }
    return nearest;
}

int GeneratedMapGame::mirrorOwner(const int owner) const
{
    if (owner == 0) {
        return 0;
    }
    return owner <= m_teamSize ? owner + m_teamSize : owner - m_teamSize;
}

bool GeneratedMapGame::isFree(const int x, const int y, const int margin) const
{
    // Keep away from the center, so an object never overlaps its own mirror
    if (std::abs(x + 0.5f - m_size / 2.f) < 3 && std::abs(y + 0.5f - m_size / 2.f) < 3) {
        return false;
    }

    for (int dy = -margin; dy <= margin; dy++) {
        for (int dx = -margin; dx <= margin; dx++) {
            if (!inside(x + dx, y + dy) || m_occupied[index(x + dx, y + dy)]) {
                return false;
            }
        }
    }
    return true;
}

void GeneratedMapGame::place(const int unitId, const int owner, const float x, const float y, const int wallOrientation)
{
    const int size = footprint(unitId);
    const int mirroredOwner = mirrorOwner(owner);

    m_placements.push_back({ unitId, owner, x, y, wallOrientation });
    m_placements.push_back({ unitId, mirroredOwner, m_size - x, m_size - y, wallOrientation });

    const int startX = int(std::floor(x - size / 2.f));
    const int startY = int(std::floor(y - size / 2.f));
    for (int ty = startY; ty < startY + size; ty++) {
        for (int tx = startX; tx < startX + size; tx++) {
            if (!inside(tx, ty)) {
                continue;
            }
            m_occupied[index(tx, ty)] = 1;
            m_occupied[mirror(index(tx, ty))] = 1;
        }
    }
}

void GeneratedMapGame::placeTile(const int unitId, const int owner, const int x, const int y)
{
    place(unitId, owner, x + 0.5f, y + 0.5f);
}

bool GeneratedMapGame::placeCluster(const int unitId, const int owner, const int count, const float minDist, const float maxDist, const int tries)
{
    std::uniform_real_distribution<float> angleDist(0, TwoPi);
    std::uniform_real_distribution<float> radiusDist(minDist, maxDist);

    for (int attempt = 0; attempt < tries; attempt++) {
        const float angle = angleDist(m_rng);
        const float radius = radiusDist(m_rng);
        const int sx = int(std::floor(m_baseX[m_currentBase] + radius * std::cos(angle)));
        const int sy = int(std::floor(m_baseY[m_currentBase] + radius * std::sin(angle)));

        auto acceptable = [&](const int x, const int y) {
            if (!isFree(x, y, 1)) {
                return false;
            }
            const float ownDistance = distanceToBase(x + 0.5f, y + 0.5f, m_currentBase);
            if (ownDistance < minDist - 1.f || ownDistance > maxDist + 2.f) {
                return false;
            }
            // Stay clearly closer to our own base than to any other
            return distanceToNearestOtherBase(x + 0.5f, y + 0.5f, m_currentBase) > ownDistance + 6.f;
        };

        if (!acceptable(sx, sy)) {
            continue;
        }

        std::vector<std::pair<int, int>> cluster = { { sx, sy } };
        std::vector<uint8_t> inCluster(m_size * m_size, 0);
        inCluster[index(sx, sy)] = 1;

        int growTries = 0;
        while (int(cluster.size()) < count && growTries++ < count * 30) {
            const std::pair<int, int> &from = cluster[std::uniform_int_distribution<size_t>(0, cluster.size() - 1)(m_rng)];
            static const int offsets[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            const int *offset = offsets[std::uniform_int_distribution<int>(0, 3)(m_rng)];
            const int nx = from.first + offset[0];
            const int ny = from.second + offset[1];
            if (!inside(nx, ny) || inCluster[index(nx, ny)] || !acceptable(nx, ny)) {
                continue;
            }
            inCluster[index(nx, ny)] = 1;
            cluster.emplace_back(nx, ny);
        }

        if (int(cluster.size()) < count) {
            continue;
        }

        for (const std::pair<int, int> &tile : cluster) {
            placeTile(unitId, owner, tile.first, tile.second);
        }
        return true;
    }

    WARN << "Failed to place cluster of" << count << "x" << unitId;
    return false;
}

bool GeneratedMapGame::placeScattered(const int unitId, const int owner, const int count, const float minDist, const float maxDist, const int margin)
{
    std::uniform_real_distribution<float> angleDist(0, TwoPi);
    std::uniform_real_distribution<float> radiusDist(minDist, maxDist);

    int placed = 0;
    for (int attempt = 0; attempt < count * 100 && placed < count; attempt++) {
        const float angle = angleDist(m_rng);
        const float radius = radiusDist(m_rng);
        const int x = int(std::floor(m_baseX[m_currentBase] + radius * std::cos(angle)));
        const int y = int(std::floor(m_baseY[m_currentBase] + radius * std::sin(angle)));
        if (!isFree(x, y, margin)) {
            continue;
        }
        if (distanceToNearestOtherBase(x + 0.5f, y + 0.5f, m_currentBase) < distanceToBase(x + 0.5f, y + 0.5f, m_currentBase) + 6.f) {
            continue;
        }
        placeTile(unitId, owner, x, y);
        placed++;
    }

    if (placed < count) {
        WARN << "Only placed" << placed << "of" << count << "x" << unitId;
    }
    return placed == count;
}

void GeneratedMapGame::placeForestAt(const int x, const int y)
{
    m_terrain[index(x, y)] = Forest;
    m_terrain[mirror(index(x, y))] = Forest;
    placeTile(ForestTree, 0, x, y);
}

bool GeneratedMapGame::growForest(const int startX, const int startY, const int size, const float minBaseDistance)
{
    auto acceptable = [&](const int x, const int y) {
        if (!inside(x, y) || m_occupied[index(x, y)] || m_noForest[index(x, y)]) {
            return false;
        }
        if (distanceToNearestBase(x + 0.5f, y + 0.5f) < minBaseDistance) {
            return false;
        }
        if (std::abs(x + 0.5f - m_size / 2.f) < 3 && std::abs(y + 0.5f - m_size / 2.f) < 3) {
            return false;
        }
        // Keep one tile free around everything that is not forest
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                const int nx = x + dx, ny = y + dy;
                if (inside(nx, ny) && m_occupied[index(nx, ny)] && m_terrain[index(nx, ny)] != Forest) {
                    return false;
                }
            }
        }
        return true;
    };

    if (!acceptable(startX, startY)) {
        return false;
    }

    std::vector<std::pair<int, int>> tiles = { { startX, startY } };
    placeForestAt(startX, startY);

    int tries = 0;
    while (int(tiles.size()) < size && tries++ < size * 40) {
        const std::pair<int, int> from = tiles[std::uniform_int_distribution<size_t>(0, tiles.size() - 1)(m_rng)];
        static const int offsets[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        const int *offset = offsets[std::uniform_int_distribution<int>(0, 3)(m_rng)];
        const int nx = from.first + offset[0];
        const int ny = from.second + offset[1];
        if (!acceptable(nx, ny)) {
            continue;
        }
        tiles.emplace_back(nx, ny);
        placeForestAt(nx, ny);
    }

    return true;
}

std::vector<float> GeneratedMapGame::valueNoise(const int cellSize)
{
    const int gridSize = m_size / cellSize + 2;
    std::vector<float> grid(gridSize * gridSize);
    std::uniform_real_distribution<float> valueDist(0.f, 1.f);
    for (float &value : grid) {
        value = valueDist(m_rng);
    }

    auto smooth = [](const float t) { return t * t * (3.f - 2.f * t); };

    std::vector<float> noise(m_size * m_size);
    for (int y = 0; y < m_size; y++) {
        for (int x = 0; x < m_size; x++) {
            const float gx = float(x) / cellSize;
            const float gy = float(y) / cellSize;
            const int ix = int(gx), iy = int(gy);
            const float fx = smooth(gx - ix), fy = smooth(gy - iy);
            const float top = grid[iy * gridSize + ix] * (1 - fx) + grid[iy * gridSize + ix + 1] * fx;
            const float bottom = grid[(iy + 1) * gridSize + ix] * (1 - fx) + grid[(iy + 1) * gridSize + ix + 1] * fx;
            noise[index(x, y)] = top * (1 - fy) + bottom * fy;
        }
    }

    // Make it symmetric
    for (int i = 0; i < m_size * m_size / 2; i++) {
        noise[mirror(i)] = noise[i];
    }

    return noise;
}

//////////////////////////////////////////////////////////////////////////////
// Generation steps

void GeneratedMapGame::chooseBasePositions(const float radiusFraction)
{
    const float angle = std::uniform_real_distribution<float>(0, TwoPi)(m_rng);
    const float radius = radiusFraction * m_size;

    // Team 1 on an arc around the angle (one half of the map), team 2 mirrored on the other half
    const float spacing = std::min(34.f / radius, 2.f / std::max(1, m_teamSize - 1));
    for (int i = 0; i < m_teamSize; i++) {
        const float baseAngle = angle + (i - (m_teamSize - 1) / 2.f) * spacing;
        m_baseX[i] = int(std::round(m_size / 2.f + radius * std::cos(baseAngle)));
        m_baseY[i] = int(std::round(m_size / 2.f + radius * std::sin(baseAngle)));

        // The town center is centered on a tile corner, so it mirrors to size - x
        m_baseX[i + m_teamSize] = m_size - m_baseX[i];
        m_baseY[i + m_teamSize] = m_size - m_baseY[i];
    }
}

void GeneratedMapGame::generateTerrainPatches(const std::vector<int> &terrains, const int count, const int minRadius, const int maxRadius)
{
    std::uniform_int_distribution<int> posDist(0, m_size - 1);
    std::uniform_int_distribution<int> radiusDist(minRadius, maxRadius);
    std::uniform_int_distribution<size_t> terrainDist(0, terrains.size() - 1);
    std::uniform_real_distribution<float> jitter(-1.5f, 1.5f);

    for (int i = 0; i < count; i++) {
        const int cx = posDist(m_rng);
        const int cy = posDist(m_rng);
        const int radius = radiusDist(m_rng);
        const int terrain = terrains[terrainDist(m_rng)];

        for (int y = cy - radius - 2; y <= cy + radius + 2; y++) {
            for (int x = cx - radius - 2; x <= cx + radius + 2; x++) {
                if (!inside(x, y)) {
                    continue;
                }
                if (std::hypot(x - cx, y - cy) > radius + jitter(m_rng)) {
                    continue;
                }
                if (m_terrain[index(x, y)] == Forest) {
                    continue;
                }
                m_terrain[index(x, y)] = terrain;
                m_terrain[mirror(index(x, y))] = terrain;
            }
        }
    }
}

void GeneratedMapGame::generateHills(const int count, const int maxHeight, const float minBaseDistance)
{
    std::uniform_int_distribution<int> posDist(0, m_size - 1);
    std::uniform_int_distribution<int> heightDist(1, maxHeight);
    std::uniform_int_distribution<int> extraRadius(2, 6);

    int made = 0;
    for (int attempt = 0; attempt < count * 20 && made < count; attempt++) {
        const int cx = posDist(m_rng);
        const int cy = posDist(m_rng);
        const int height = heightDist(m_rng);
        const float radius = 3.f * height + extraRadius(m_rng);

        if (distanceToNearestBase(cx, cy) < minBaseDistance + radius) {
            continue;
        }

        for (int y = int(cy - radius); y <= int(cy + radius); y++) {
            for (int x = int(cx - radius); x <= int(cx + radius); x++) {
                if (!inside(x, y)) {
                    continue;
                }
                const float distance = std::hypot(x - cx, y - cy);
                if (distance >= radius) {
                    continue;
                }
                const int elevation = int(std::ceil(height * (1.f - distance / radius)));
                const int i = index(x, y);
                m_elevation[i] = std::max(m_elevation[i], elevation);
                m_elevation[mirror(i)] = m_elevation[i];
            }
        }
        made++;
    }
}

void GeneratedMapGame::smoothElevation()
{
    // Bases are flat
    for (int y = 0; y < m_size; y++) {
        for (int x = 0; x < m_size; x++) {
            if (distanceToNearestBase(x + 0.5f, y + 0.5f) < 8.f) {
                m_elevation[index(x, y)] = 0;
            }
        }
    }

    // Neighboring tiles can differ at most by one level
    bool changed = true;
    while (changed) {
        changed = false;
        for (int y = 0; y < m_size; y++) {
            for (int x = 0; x < m_size; x++) {
                int lowestNeighbor = m_elevation[index(x, y)];
                for (int dy = -1; dy <= 1; dy++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        if (inside(x + dx, y + dy)) {
                            lowestNeighbor = std::min(lowestNeighbor, m_elevation[index(x + dx, y + dy)]);
                        }
                    }
                }
                if (m_elevation[index(x, y)] > lowestNeighbor + 1) {
                    m_elevation[index(x, y)] = lowestNeighbor + 1;
                    changed = true;
                }
            }
        }
    }
}

void GeneratedMapGame::placeStartingUnits()
{
    const float bx = m_baseX[m_currentBase];
    const float by = m_baseY[m_currentBase];
    const int owner = m_currentBase + 1;

    place(TownCenter, owner, bx, by);

    // Villagers and scout around the town center
    place(MaleVillager, owner, bx - 3.f, by + 0.5f);
    place(MaleVillager, owner, bx + 0.5f, by - 3.f);
    place(FemaleVillager, owner, bx + 3.f, by + 0.5f);
    place(EagleScout, owner, bx + 0.5f, by + 3.5f);
}

void GeneratedMapGame::placeBaseResources(const bool includeHunt)
{
    placeCluster(ForageBush, 0, 6, 6.f, 9.f);
    placeCluster(GoldMine, 0, 7, 8.f, 11.f);
    placeCluster(StoneMine, 0, 5, 9.f, 12.f);
    placeCluster(GoldMine, 0, 4, 12.f, 16.f);
    placeCluster(StoneMine, 0, 4, 12.f, 16.f);
    placeScattered(Turkey, m_currentBase + 1, 4, 3.5f, 6.f, 0);
    placeScattered(OakTree, 0, 4, 5.f, 8.f, 1);

    if (includeHunt) {
        placeScattered(Boar, 0, 2, 13.f, 17.f, 1);
        placeScattered(Deer, 0, 4, 16.f, 22.f, 0);
    }
}

void GeneratedMapGame::generateArabia()
{
    std::fill(m_terrain.begin(), m_terrain.end(), int(Dirt));
    chooseBasePositions(0.33f);

    const int area = m_size * m_size;
    generateTerrainPatches({ Dirt3, Dirt2, Grass, Grass2, Grass3 }, area / 450, 3, 9);
    generateHills(area / 1400, 2, 10.f);
    smoothElevation();

    // Every base of team 1, each one is mirrored for its counterpart in team 2
    for (m_currentBase = 0; m_currentBase < m_teamSize; m_currentBase++) {
        placeStartingUnits();
        placeBaseResources(true);

        // Woodlines near each base
        std::uniform_real_distribution<float> angleDist(0, TwoPi);
        for (const auto &woodline : { std::pair<float, int>(13.f, 45), std::pair<float, int>(19.f, 30) }) {
            for (int attempt = 0; attempt < 50; attempt++) {
                const float angle = angleDist(m_rng);
                const int x = int(m_baseX[m_currentBase] + woodline.first * std::cos(angle));
                const int y = int(m_baseY[m_currentBase] + woodline.first * std::sin(angle));
                if (distanceToNearestOtherBase(x, y, m_currentBase) < distanceToBase(x, y, m_currentBase) + 8.f) {
                    continue;
                }
                if (growForest(x, y, woodline.second, 9.f)) {
                    break;
                }
            }
        }

        // Extra gold and stone away from the bases
        placeCluster(GoldMine, 0, 4, 20.f, 30.f);
        placeCluster(GoldMine, 0, 4, 20.f, 30.f);
        placeCluster(StoneMine, 0, 4, 20.f, 30.f);
    }
    m_currentBase = 0;

    // Scattered forests over the rest of the map
    std::uniform_int_distribution<int> posDist(0, m_size - 1);
    std::uniform_int_distribution<int> sizeDist(25, 70);
    const int forestCount = area / 1100;
    int forests = 0;
    for (int attempt = 0; attempt < forestCount * 20 && forests < forestCount; attempt++) {
        const int x = posDist(m_rng);
        const int y = posDist(m_rng);
        if (distanceToNearestBase(x, y) < 20.f) {
            continue;
        }
        if (growForest(x, y, sizeDist(m_rng), 16.f)) {
            forests++;
        }
    }
}

void GeneratedMapGame::generateArena()
{
    std::fill(m_terrain.begin(), m_terrain.end(), int(Grass));

    const int area = m_size * m_size;
    const float centerX = m_size / 2.f, centerY = m_size / 2.f;

    // Half the side of the square around each base
    const int wallHalf = std::clamp(int(std::round(m_size * 0.17f)), 14, 40);

    // Bases sit on the edge of the central clearing, with their back in the
    // forest along the map edge; keep the whole square inside the map
    {
        const float angle = std::uniform_real_distribution<float>(0, TwoPi)(m_rng);
        const float maxOffset = m_size / 2.f - wallHalf - 3.f;
        const float axisFactor = std::max(std::abs(std::cos(angle)), std::abs(std::sin(angle)));
        const float radius = std::min(0.40f * m_size, maxOffset / axisFactor);
        m_baseX[0] = int(std::round(centerX + radius * std::cos(angle)));
        m_baseY[0] = int(std::round(centerY + radius * std::sin(angle)));
        m_baseX[1] = m_size - m_baseX[0];
        m_baseY[1] = m_size - m_baseY[0];
    }
    const float baseToCenter = std::hypot(centerX - m_baseX[0], centerY - m_baseY[0]);

    generateTerrainPatches({ Grass2, Grass3 }, area / 700, 3, 8);
    smoothElevation();

    // The square covers tiles [base - half, base + half - 1]; its border is
    // either wall (facing the clearing) or forest (towards the map edge)
    auto onBorder = [&](const int x, const int y, const int player) {
        const int minX = m_baseX[player] - wallHalf, maxX = m_baseX[player] + wallHalf - 1;
        const int minY = m_baseY[player] - wallHalf, maxY = m_baseY[player] + wallHalf - 1;
        if (x < minX || x > maxX || y < minY || y > maxY) {
            return false;
        }
        return x == minX || x == maxX || y == minY || y == maxY;
    };
    auto inBase = [&](const int x, const int y, const int player) {
        return x > m_baseX[player] - wallHalf && x < m_baseX[player] + wallHalf - 1
            && y > m_baseY[player] - wallHalf && y < m_baseY[player] + wallHalf - 1;
    };
    auto inAnyBase = [&](const int x, const int y) { return inBase(x, y, 0) || inBase(x, y, 1); };
    auto onAnyBorder = [&](const int x, const int y) { return onBorder(x, y, 0) || onBorder(x, y, 1); };
    auto nearAnyBase = [&](const int x, const int y, const int margin) {
        for (int player = 0; player < 2; player++) {
            if (std::max(std::abs(x + 0.5f - m_baseX[player]), std::abs(y + 0.5f - m_baseY[player])) < wallHalf + margin) {
                return true;
            }
        }
        return false;
    };

    // Forest outside the clearing, with a ragged edge
    const std::vector<float> noise = valueNoise(8);
    const float clearingRadius = std::max(baseToCenter, 0.38f * m_size);
    auto outerForest = [&](const int x, const int y) {
        const float distance = std::hypot(x + 0.5f - centerX, y + 0.5f - centerY);
        return distance > clearingRadius + (noise[index(x, y)] - 0.5f) * 10.f;
    };

    // The base is open ground; only along the sides facing the map edge (the
    // ones in the forest) a ragged strip of forest stays inside, as a woodline
    auto baseForest = [&](const int x, const int y, const int player) {
        if (!outerForest(x, y)) {
            return false;
        }
        const float px = x + 0.5f, py = y + 0.5f;
        const float toBorder = wallHalf - std::max(std::abs(px - m_baseX[player]), std::abs(py - m_baseY[player]));
        const float depth = 3.f + noise[index(x, y)] * 6.f;
        return toBorder < depth && distanceToBase(px, py, player) > 10.f;
    };

    std::vector<uint8_t> forestMask(area, 0);
    for (int y = 0; y < m_size; y++) {
        for (int x = 0; x < m_size; x++) {
            if (inBase(x, y, 0) || onBorder(x, y, 0)) {
                forestMask[index(x, y)] = baseForest(x, y, 0);
            } else if (inBase(x, y, 1) || onBorder(x, y, 1)) {
                forestMask[index(x, y)] = baseForest(x, y, 1);
            } else {
                forestMask[index(x, y)] = outerForest(x, y);
            }
        }
    }

    placeStartingUnits();

    // Stone wall, only where the border faces the clearing, with a gate in
    // the middle of every side that has a long enough stretch of wall
    {
        const int minX = m_baseX[0] - wallHalf, maxX = m_baseX[0] + wallHalf - 1;
        const int minY = m_baseY[0] - wallHalf, maxY = m_baseY[0] + wallHalf - 1;
        auto wallTile = [&](const int x, const int y) {
            return onBorder(x, y, 0) && inside(x, y) && !forestMask[index(x, y)] && !m_occupied[index(x, y)];
        };
        // A side runs from first to last (corners excluded), along x or y
        auto placeGate = [&](const bool alongX, const int fixed, const int first, const int last) {
            int bestStart = 0, bestLength = 0;
            for (int i = first; i <= last;) {
                if (!(alongX ? wallTile(i, fixed) : wallTile(fixed, i))) {
                    i++;
                    continue;
                }
                const int start = i;
                while (i <= last && (alongX ? wallTile(i, fixed) : wallTile(fixed, i))) {
                    i++;
                }
                if (i - start > bestLength) {
                    bestStart = start;
                    bestLength = i - start;
                }
            }
            // Wall on both sides of the gate, so it isn't just a hole
            if (bestLength < 8) {
                return;
            }
            const int gateStart = bestStart + bestLength / 2 - 2; // gate covers 4 tiles
            if (alongX) {
                place(GateAlongX, 1, gateStart + 2.f, fixed + 0.5f);
            } else {
                place(GateAlongY, 1, fixed + 0.5f, gateStart + 2.f);
            }
        };
        placeGate(true, minY, minX + 1, maxX - 1);
        placeGate(true, maxY, minX + 1, maxX - 1);
        placeGate(false, minX, minY + 1, maxY - 1);
        placeGate(false, maxX, minY + 1, maxY - 1);

        for (int y = minY; y <= maxY; y++) {
            for (int x = minX; x <= maxX; x++) {
                if (!wallTile(x, y)) {
                    continue;
                }
                const bool alongX = (y == minY || y == maxY);
                const bool alongY = (x == minX || x == maxX);
                int orientation = 2; // corner
                if (alongX && !alongY) {
                    orientation = 1;
                } else if (alongY && !alongX) {
                    orientation = 0;
                }
                place(StoneWall, 1, x + 0.5f, y + 0.5f, orientation);
            }
        }
    }

    // Temporarily blocks tiles, so the placement helpers only use the rest
    auto withBlocked = [&](const std::function<bool(int, int)> &blocked, const std::function<void()> &placeObjects) {
        const std::vector<uint8_t> saved = m_occupied;
        for (int i = 0; i < area; i++) {
            if (blocked(i % m_size, i / m_size)) {
                m_occupied[i] = 1;
            }
        }
        placeObjects();
        for (int i = 0; i < area; i++) {
            if (blocked(i % m_size, i / m_size)) {
                m_occupied[i] = saved[i];
            }
        }
    };

    // Resources inside the base, in front of the woodline
    withBlocked([&](const int x, const int y) { return forestMask[index(x, y)] || !inAnyBase(x, y); }, [&]() {
        const float inner = std::min(wallHalf - 2.f, 16.f);
        placeCluster(ForageBush, 0, 6, 5.f, 8.f);
        placeCluster(GoldMine, 0, 7, 7.f, 12.f);
        placeCluster(StoneMine, 0, 5, 7.f, 13.f);
        placeCluster(GoldMine, 0, 4, 10.f, inner);
        placeScattered(Turkey, m_currentBase + 1, 4, 3.5f, 6.f, 0);
        placeScattered(Boar, 0, 2, 8.f, inner, 1);
        placeScattered(OakTree, 0, 3, 5.f, 8.f, 1);
    });

    // Contested resources and hunt in the clearing
    withBlocked([&](const int x, const int y) { return forestMask[index(x, y)] || nearAnyBase(x, y, 3); }, [&]() {
        placeCluster(GoldMine, 0, 5, wallHalf + 4.f, baseToCenter);
        placeCluster(GoldMine, 0, 5, wallHalf + 4.f, baseToCenter);
        placeCluster(StoneMine, 0, 4, wallHalf + 4.f, baseToCenter);
        placeScattered(Deer, 0, 4, wallHalf + 4.f, baseToCenter, 0);
    });

    // A few small groves in the clearing
    for (int i = 0; i < area; i++) {
        if (forestMask[i] || nearAnyBase(i % m_size, i / m_size, 3)) {
            m_noForest[i] = 1;
        }
    }
    {
        std::uniform_int_distribution<int> posDist(0, m_size - 1);
        std::uniform_int_distribution<int> sizeDist(8, 20);
        const int groveCount = std::max(3, area / 3000);
        int groves = 0;
        for (int attempt = 0; attempt < groveCount * 30 && groves < groveCount; attempt++) {
            const int x = posDist(m_rng), y = posDist(m_rng);
            if (!m_noForest[index(x, y)] && growForest(x, y, sizeDist(m_rng), wallHalf + 4.f)) {
                groves++;
            }
        }
    }

    // Fill the forest; on the border of a base trees replace the wall, so
    // they are always placed there to keep the base closed
    for (int i = 0; i < area / 2; i++) {
        if (!forestMask[i] || m_occupied[i]) {
            continue;
        }
        const int x = i % m_size, y = i / m_size;
        if (std::abs(x + 0.5f - centerX) < 3 && std::abs(y + 0.5f - centerY) < 3) {
            continue;
        }
        if (!onAnyBorder(x, y)) {
            bool nearObject = false;
            for (int dy = -1; dy <= 1 && !nearObject; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    const int nx = x + dx, ny = y + dy;
                    if (inside(nx, ny) && m_occupied[index(nx, ny)] && m_terrain[index(nx, ny)] != Forest && !onAnyBorder(nx, ny)) {
                        nearObject = true;
                        break;
                    }
                }
            }
            if (nearObject) {
                continue;
            }
        }
        placeForestAt(x, y);
    }
}

void GeneratedMapGame::applyToMap()
{
    m_map->setupEmpty(m_size, m_size, m_terrain.empty() ? Grass : m_terrain[0]);

    for (int y = 0; y < m_size; y++) {
        for (int x = 0; x < m_size; x++) {
            MapTile &tile = m_map->getTileAt(x, y);
            tile.terrainId = m_terrain[index(x, y)];
            tile.elevation = m_elevation[index(x, y)];
        }
    }
}

//////////////////////////////////////////////////////////////////////////////
// ISampleGame

void GeneratedMapGame::setupMap()
{
    const int area = m_size * m_size;
    m_terrain.assign(area, Grass);
    m_elevation.assign(area, 0);
    m_occupied.assign(area, 0);
    m_noForest.assign(area, 0);
    m_placements.clear();

    switch (m_style) {
    case Style::Arabia:
        generateArabia();
        break;
    case Style::Arena:
        generateArena();
        break;
    }

    applyToMap();

    std::cout << "Map ready: " << m_placements.size() << " objects";
    for (size_t i = 0; i < m_baseX.size(); i++) {
        std::cout << (i == 0 ? ", " : "; ") << "player " << (i + 1) << " at (" << m_baseX[i] << ", " << m_baseY[i] << ")";
    }
    std::cout << std::endl;
}

void GeneratedMapGame::setupActors(const ResourceMap &defaultResources)
{
    ResourceMap startingResources = defaultResources;
    if (Config::fastTest()) {
        for (const genie::ResourceType type : { genie::ResourceType::FoodStorage, genie::ResourceType::WoodStorage,
                                                genie::ResourceType::StoneStorage, genie::ResourceType::GoldStorage }) {
            startingResources[type] = 99999;
        }
    }

    m_gaiaPlayer = std::make_shared<Player>(UnitManager::GaiaID, 0, m_map, startingResources);
    m_gaiaPlayer->playerColor = -1;

    if (Config::testArmy()) {
        // Room for the whole test army and more
        startingResources[genie::ResourceType::PopulationHeadroom] += 500;
    }

    m_players.clear();
    for (int i = 0; i < m_teamSize * 2; i++) {
        m_players.push_back(std::make_shared<Player>(i + 1, m_civId, m_map, startingResources));
        m_players[i]->playerColor = i;

        if (Config::testArmy()) {
            // Feudal, Castle and Imperial Age (the data calls them 101, 102, 103)
            for (const int age : { 101, 102, 103 }) {
                m_players[i]->applyResearch(age);
            }
        }
    }

    // We watch AI matches, so show the whole map without fog; never on a
    // server, there every player must only see what its team sees
    if (!Config::Inst().isOptionSet(Config::Server)) {
        m_players[0]->visibility->revealAll();
    }
}

void GeneratedMapGame::setupUnits()
{
    std::uniform_real_distribution<float> angleDist(0, TwoPi);

    for (const Placement &placement : m_placements) {
        const Player::Ptr &owner = placement.owner == 0 ? m_gaiaPlayer : m_players[placement.owner - 1];

        Unit::Ptr unit = UnitFactory::Inst().createUnit(placement.unitId, owner, *m_unitManager);
        if (!unit) {
            WARN << "Failed to create unit" << placement.unitId;
            continue;
        }

        MapPos position(placement.x * Constants::TILE_SIZE, placement.y * Constants::TILE_SIZE, 0);
        if (isStaticObject(placement.unitId)) {
            position = m_map->snapPositionToGrid(position, Size(unit->data()->Size));
        } else if (m_map->isValidPosition(position)) {
            position.z = m_map->elevationAt(position);
        }

        m_unitManager->add(unit, position);

        if (placement.wallOrientation >= 0) {
            if (unit->renderer().sprite()) {
                unit->setAngle(unit->renderer().sprite()->orientationToAngle(placement.wallOrientation));
            }
        } else if (!isStaticObject(placement.unitId)) {
            unit->setAngle(angleDist(m_rng));
        }

        // Variation for trees, mines and bushes
        if (placement.owner == 0 && unit->renderer().frameCount() > 1) {
            unit->renderer().setCurrentFrame(m_rng() % unit->renderer().frameCount());
        }
    }

    if (Config::testArmy()) {
        spawnTestArmy();
    }
}

void GeneratedMapGame::spawnTestArmy()
{
    // Every land unit trained at the barracks, archery range, stable, siege
    // workshop, castle (all the unique units) and monastery, also the ones
    // this civilization doesn't have
    static const std::vector<int> trainLocations = { 12, 87, 101, 49, 82, 104 };

    const int bases = std::min<int>(m_baseX.size(), 2);
    for (int base = 0; base < bases; base++) {
        const int owner = base == 0 ? 1 : mirrorOwner(1);
        if (owner < 1 || owner > int(m_players.size())) {
            continue;
        }
        const Player::Ptr &player = m_players[owner - 1];

        std::vector<int> unitIds;
        for (const genie::Unit &data : DataManager::Inst().civilization(m_civId).Units) {
            if (data.Type != genie::Unit::CreatableType) {
                continue;
            }
            if (std::find(trainLocations.begin(), trainLocations.end(), data.Creatable.TrainLocationID) == trainLocations.end()) {
                continue;
            }
            unitIds.push_back(data.ID);
        }

        // In front of the town center, towards the middle of the map, on
        // free tiles two apart
        const float centerX = m_size / 2.f, centerY = m_size / 2.f;
        const float toCenterX = centerX - m_baseX[base], toCenterY = centerY - m_baseY[base];
        const float length = std::max(std::hypot(toCenterX, toCenterY), 1.f);
        const float startX = m_baseX[base] + toCenterX / length * 12.f;
        const float startY = m_baseY[base] + toCenterY / length * 12.f;

        std::vector<std::pair<float, int>> candidates;
        for (int y = 0; y < m_size; y += 2) {
            for (int x = 0; x < m_size; x += 2) {
                if (!isFree(x, y, 1) || distanceToBase(x + 0.5f, y + 0.5f, base) < 5.f) {
                    continue;
                }
                candidates.push_back({ std::hypot(x + 0.5f - startX, y + 0.5f - startY), index(x, y) });
            }
        }
        std::sort(candidates.begin(), candidates.end());

        const float facing = std::atan2(toCenterY, toCenterX);
        size_t next = 0;
        for (const int unitId : unitIds) {
            if (next >= candidates.size()) {
                WARN << "No room for the test army";
                break;
            }
            const int tile = candidates[next++].second;

            Unit::Ptr unit = UnitFactory::Inst().createUnit(unitId, player, *m_unitManager);
            if (!unit) {
                WARN << "Failed to create test unit" << unitId;
                continue;
            }
            MapPos position((tile % m_size + 0.5f) * Constants::TILE_SIZE, (tile / m_size + 0.5f) * Constants::TILE_SIZE, 0);
            position.z = m_map->elevationAt(position);
            m_unitManager->add(unit, position);
            unit->setAngle(facing);
        }
        std::cout << "Test army: " << unitIds.size() << " units for player " << owner << std::endl;
    }
}

bool GeneratedMapGame::startCameraPosition(MapPos &pos) const
{
    pos = MapPos(m_baseX[0] * Constants::TILE_SIZE, m_baseY[0] * Constants::TILE_SIZE);
    return true;
}

bool GeneratedMapGame::writePreview(const std::string &path, const int scale) const
{
    struct Color { uint8_t r, g, b; };

    auto terrainColor = [](const int terrain) -> Color {
        switch (terrain) {
        case Grass: return { 92, 140, 52 };
        case Grass2: return { 104, 150, 60 };
        case Grass3: return { 84, 128, 48 };
        case Dirt: return { 176, 148, 96 };
        case Dirt2: return { 160, 132, 84 };
        case Dirt3: return { 188, 160, 108 };
        case Forest: return { 28, 72, 28 };
        default: return { 128, 128, 128 };
        }
    };

    auto objectColor = [](const int unitId, const int owner, Color &color) {
        const Color players[8] = { { 40, 80, 230 }, { 220, 40, 40 }, { 40, 200, 60 }, { 230, 220, 40 },
                                   { 40, 210, 220 }, { 170, 60, 200 }, { 150, 150, 150 }, { 240, 130, 30 } };
        switch (unitId) {
        case GoldMine: color = { 250, 210, 30 }; return true;
        case StoneMine: color = { 170, 170, 180 }; return true;
        case ForageBush: color = { 230, 90, 170 }; return true;
        case Boar: case Deer: color = { 120, 70, 30 }; return true;
        case OakTree: color = { 20, 100, 20 }; return true;
        case TownCenter: case StoneWall: case GateAlongX: case GateAlongY: case Turkey:
        case MaleVillager: case FemaleVillager: case EagleScout:
            color = owner > 0 ? players[(owner - 1) % 8] : Color{ 255, 255, 255 }; return true;
        default: return false;
        }
    };

    std::vector<Color> tiles(m_size * m_size);
    for (int i = 0; i < m_size * m_size; i++) {
        Color color = terrainColor(m_terrain[i]);
        const int light = m_elevation[i] * 18;
        color.r = uint8_t(std::min(255, color.r + light));
        color.g = uint8_t(std::min(255, color.g + light));
        color.b = uint8_t(std::min(255, color.b + light));
        tiles[i] = color;
    }
    for (const Placement &placement : m_placements) {
        Color color;
        if (!objectColor(placement.unitId, placement.owner, color)) {
            continue;
        }
        const int size = footprint(placement.unitId);
        const int startX = int(std::floor(placement.x - size / 2.f));
        const int startY = int(std::floor(placement.y - size / 2.f));
        for (int y = startY; y < startY + size; y++) {
            for (int x = startX; x < startX + size; x++) {
                if (inside(x, y)) {
                    tiles[index(x, y)] = color;
                }
            }
        }
    }

    std::ofstream file(path, std::ios::binary);
    if (!file.is_open()) {
        WARN << "Failed to open" << path;
        return false;
    }
    const int pixels = m_size * scale;
    file << "P6\n" << pixels << " " << pixels << "\n255\n";
    for (int py = 0; py < pixels; py++) {
        for (int px = 0; px < pixels; px++) {
            const Color &color = tiles[index(px / scale, py / scale)];
            file.put(char(color.r)).put(char(color.g)).put(char(color.b));
        }
    }
    return file.good();
}
