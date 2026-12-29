#include "DuelGameSample.h"

#include "core/Constants.h"
#include "core/Logger.h"
#include "global/Config.h"
#include "mechanics/Map.h"
#include "mechanics/MapTile.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"
#include "render/GraphicRender.h"
#include "resource/Sprite.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace {
enum : int {
    Grass = 0,
    Dirt = 6,

    TownCenter = 109,
    House = 70,
    MaleVillager = 83,
    FemaleVillager = 293,
    Monk = 125,
    Militia = 74,
    GoldMine = 66,
    OakTree = 349,
};
}

DuelGameSample::DuelGameSample(const std::shared_ptr<Map> &map, const std::shared_ptr<UnitManager> &unitManager) :
    m_map(map),
    m_unitManager(unitManager)
{
    Config &config = Config::Inst();
    if (config.isOptionSet(Config::TeamSize)) {
        try {
            m_teamSize = std::clamp(std::stoi(config.getValue(Config::TeamSize)), 1, 4);
        } catch (const std::exception &) {
            WARN << "Invalid team size" << config.getValue(Config::TeamSize);
        }
    }
    m_rows = std::max(48, 18 * m_teamSize + 12);
}

float DuelGameSample::baseY(const int indexInTeam) const
{
    const float spacing = float(m_rows) / m_teamSize;
    return spacing * (indexInTeam + 0.5f);
}

void DuelGameSample::setupMap()
{
    m_map->setupEmpty(m_cols, m_rows, Grass);

    // A dirt strip along the middle line, to see where the halves meet
    for (int y = 0; y < m_rows; y++) {
        for (int x = m_cols / 2 - 1; x <= m_cols / 2; x++) {
            m_map->getTileAt(x, y).terrainId = Dirt;
        }
    }
}

void DuelGameSample::setupActors(const ResourceMap &startingResources)
{
    m_gaiaPlayer = std::make_shared<Player>(UnitManager::GaiaID, 0, m_map, startingResources);
    m_gaiaPlayer->playerColor = -1;

    m_players.clear();
    for (int i = 0; i < m_teamSize * 2; i++) {
        m_players.push_back(std::make_shared<Player>(i + 1, 1, m_map, startingResources));
        m_players[i]->playerColor = i;
        m_players[i]->name = "Player " + std::to_string(i + 1);
    }
}

void DuelGameSample::place(const int unitId, const std::shared_ptr<Player> &owner, const float x, const float y)
{
    Unit::Ptr unit = UnitFactory::Inst().createUnit(unitId, owner, *m_unitManager);
    if (!unit) {
        WARN << "Failed to create unit" << unitId;
        return;
    }
    MapPos position(x * Constants::TILE_SIZE, y * Constants::TILE_SIZE, 0);
    if (unit->isBuilding() || unit->data()->Speed <= 0.f) {
        position = m_map->snapPositionToGrid(position, Size(unit->data()->Size));
    }
    m_unitManager->add(unit, position);
    unit->setAngle(owner->playerId <= m_teamSize ? 0.f : float(M_PI));
}

void DuelGameSample::setupUnits()
{
    for (int i = 0; i < m_teamSize * 2; i++) {
        const std::shared_ptr<Player> &owner = m_players[i];
        const bool west = i < m_teamSize;
        const float y = baseY(i % m_teamSize);
        const float homeX = west ? 9.f : m_cols - 9.f;
        const float frontX = west ? m_cols / 2.f - 7.f : m_cols / 2.f + 7.f;
        const float side = west ? 1.f : -1.f;

        place(TownCenter, owner, homeX, y);
        place(House, owner, homeX, y - 6.f); // the town center alone doesn't house everyone
        place(MaleVillager, owner, homeX + side * 3.f, y - 2.f);
        place(MaleVillager, owner, homeX + side * 3.f, y);
        place(FemaleVillager, owner, homeX + side * 3.f, y + 2.f);
        place(GoldMine, m_gaiaPlayer, homeX - side * 1.f, y + 6.f);

        place(Monk, owner, frontX, y);
        place(Militia, owner, frontX - side * 2.f, y - 1.5f);
        place(Militia, owner, frontX - side * 2.f, y + 1.5f);
    }

    // Trees along the top and bottom edges
    for (int x = 2; x < m_cols - 2; x += 2) {
        place(OakTree, m_gaiaPlayer, x + 0.5f, 1.5f);
        place(OakTree, m_gaiaPlayer, x + 0.5f, m_rows - 1.5f);
    }
}

bool DuelGameSample::startCameraPosition(MapPos &pos) const
{
    pos = MapPos(9.f * Constants::TILE_SIZE, baseY(0) * Constants::TILE_SIZE);
    return true;
}
