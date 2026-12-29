#pragma once

#include "ISampleGame.h"

#include <memory>
#include <vector>

class Map;
class UnitManager;
struct Player;

/// A small map for testing network matches: two teams of N players (N from
/// --team-size), team 1 on the west half and team 2 on the east half. Each
/// player has a town center and villagers at home, and a monk and some militia
/// close to the middle line, so fog, team vision and conversion are quick to try.
class DuelGameSample : public ISampleGame
{
public:
    DuelGameSample(const std::shared_ptr<Map> &map, const std::shared_ptr<UnitManager> &unitManager);

    void setupMap() override;
    void setupActors(const ResourceMap &startingResources) override;
    void setupUnits() override;

    std::shared_ptr<Player> getGaiaPlayer() override { return m_gaiaPlayer; }
    std::shared_ptr<Player> getHumanPlayer() override { return m_players[0]; }
    std::shared_ptr<Player> getEnemyPlayer() override { return m_players[m_teamSize]; }
    std::vector<std::shared_ptr<Player>> players() override { return m_players; }

    bool startCameraPosition(MapPos &pos) const override;

private:
    void place(const int unitId, const std::shared_ptr<Player> &owner, const float x, const float y);
    float baseY(const int indexInTeam) const;

    std::shared_ptr<Map> m_map;
    std::shared_ptr<UnitManager> m_unitManager;

    std::shared_ptr<Player> m_gaiaPlayer;
    std::vector<std::shared_ptr<Player>> m_players;

    int m_teamSize = 1;
    int m_cols = 64;
    int m_rows = 48;
};
