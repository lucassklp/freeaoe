#pragma once

#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "ISampleGame.h"
#include "core/ResourceMap.h"
#include "core/Types.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"

class UnitManager;

/// Procedurally generated 1v1 maps for AI matches.
///
/// Every map is point-symmetric around its center: whatever is generated for
/// player 1 is mirrored for player 2, so both sides start with exactly the same
/// terrain, resources and distances. The same seed always gives the same map.
///
/// With teams of N players (--team-size, 1 to 4) the map is split in two halves:
/// the N bases of team 1 (players 1..N) are spread over one half, and each one
/// is mirrored for the matching player of team 2 (players N+1..2N).
///
///  - Arabia: open land with hills, scattered woods and resources near each base.
///  - Arena: each base is enclosed by a square stone wall without gates, with
///    its back in the forest that fills the map edges, around an open center.
class GeneratedMapGame : public ISampleGame
{
public:
    enum class Style {
        Arabia,
        Arena
    };

    GeneratedMapGame(const MapPtr &map, const std::shared_ptr<UnitManager> &unitManager, const Style style);

    void setupMap() override;
    void setupActors(const ResourceMap &startingResources) override;
    void setupUnits() override;

    Player::Ptr getGaiaPlayer() override { return m_gaiaPlayer; }
    Player::Ptr getHumanPlayer() override { return m_players[0]; }
    Player::Ptr getEnemyPlayer() override { return m_players[m_teamSize]; }
    std::vector<Player::Ptr> players() override { return m_players; }
    int teamSize() const { return m_teamSize; }

    bool startCameraPosition(MapPos &pos) const override;

    /// Writes a top-down picture of the generated map (binary PPM), call after setupMap()
    bool writePreview(const std::string &path, const int scale = 4) const;
    uint32_t seed() const { return m_seed; }

private:
    /// An object to create, in tile coordinates (center of the object)
    struct Placement {
        int unitId;
        int owner; // 0 = gaia, otherwise the player id
        float x;
        float y;
        int wallOrientation = -1;
    };

    // Tile helpers
    int index(const int x, const int y) const { return y * m_size + x; }
    bool inside(const int x, const int y) const { return x >= 0 && y >= 0 && x < m_size && y < m_size; }
    int mirror(const int i) const { return m_size * m_size - 1 - i; }
    float distanceToBase(const float x, const float y, const int player) const;
    float distanceToNearestBase(const float x, const float y) const;
    float distanceToNearestOtherBase(const float x, const float y, const int base) const;
    int mirrorOwner(const int owner) const;
    bool isFree(const int x, const int y, const int margin) const;
    void spawnTestArmy();

    // Placement helpers, all of them place the object and its mirror
    void place(const int unitId, const int owner, const float x, const float y, const int wallOrientation = -1);
    void placeTile(const int unitId, const int owner, const int x, const int y);
    bool placeCluster(const int unitId, const int owner, const int count, const float minDist, const float maxDist, const int tries = 200);
    bool placeScattered(const int unitId, const int owner, const int count, const float minDist, const float maxDist, const int margin);
    bool growForest(const int startX, const int startY, const int size, const float minBaseDistance);
    void placeForestAt(const int x, const int y);

    // Generation steps
    void chooseBasePositions(const float radiusFraction);
    void generateTerrainPatches(const std::vector<int> &terrains, const int count, const int minRadius, const int maxRadius);
    void generateHills(const int count, const int maxHeight, const float minBaseDistance);
    void smoothElevation();
    void placeStartingUnits();
    void placeBaseResources(const bool includeHunt);
    void generateArabia();
    void generateArena();
    std::vector<float> valueNoise(const int cellSize);

    void applyToMap();

    MapPtr m_map;
    std::shared_ptr<UnitManager> m_unitManager;
    Style m_style;

    uint32_t m_seed = 0;
    std::mt19937 m_rng;

    int m_size = 168;
    int m_teamSize = 1;
    int m_currentBase = 0; // which base of team 1 the placement helpers work around
    int m_civId = 15; // Aztecs, the most complete civ in the trial data

    std::vector<int> m_terrain;
    std::vector<int> m_elevation;
    std::vector<uint8_t> m_occupied;
    std::vector<uint8_t> m_noForest;
    std::vector<Placement> m_placements;

    // Base (town center) centers in tile coordinates, the town center covers [x-2, x+1]
    // Index = player id - 1, the first half is team 1
    std::vector<int> m_baseX;
    std::vector<int> m_baseY;

    Player::Ptr m_gaiaPlayer;
    std::vector<Player::Ptr> m_players;
};
