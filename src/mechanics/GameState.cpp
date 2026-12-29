/*
    <one line to give the program's name and a brief idea of what it does.>
    Copyright (C) 2011  <copyright holder> <email>

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "GameState.h"

#include "UnitFactory.h"
#include "ScenarioController.h"

#include <Engine.h>
#include "render/SfmlRenderTarget.h"
#include "resource/DataManager.h"
#include "resource/AssetManager.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "core/ResourceMap.h"
#include "core/Types.h"
#include "debug/ISampleGame.h"
#include "debug/SampleGameFactory.h"
#include "debug/ISampleGame.h"
#include "global/EventManager.h"
#include "global/Config.h"
#include "mechanics/UnitManager.h"
#include "mechanics/Player.h"
#include "mechanics/Map.h"
#include "actions/ActionMove.h"
#include "mechanics/pathfinding/HierarchicalGraph.h"
#include "mechanics/pathfinding/PathfindingService.h"

#include "resource/LanguageManager.h"
#include "render/Camera.h"

#include <genie/resource/Color.h>
#include "genie/script/ScnFile.h"

#include <SFML/Graphics/RenderTarget.hpp>

#include <iostream>
#include <set>
#include <render/GraphicRender.h>

std::unordered_map<GameType, ResourceMap> GameState::defaultStartingResources = {
    {
        GameType::Default, {
            { genie::ResourceType::FoodStorage, 500 },
            { genie::ResourceType::WoodStorage, 500 },
            { genie::ResourceType::StoneStorage, 500 },
            { genie::ResourceType::GoldStorage, 500 },
        }
    },
    {
        GameType::HighResource, {
            { genie::ResourceType::FoodStorage, 1000 },
            { genie::ResourceType::WoodStorage, 1000 },
            { genie::ResourceType::StoneStorage, 800 },
            { genie::ResourceType::GoldStorage, 700 },
        }
    },
    {
        GameType::MediumResource, {
            { genie::ResourceType::FoodStorage, 500 },
            { genie::ResourceType::WoodStorage, 500 },
            { genie::ResourceType::StoneStorage, 400 },
            { genie::ResourceType::GoldStorage, 300 },
        }
    },
    {
        GameType::KingOfTheHill, {
            { genie::ResourceType::FoodStorage, 200 },
            { genie::ResourceType::WoodStorage, 200 },
            { genie::ResourceType::StoneStorage, 200 },
            { genie::ResourceType::GoldStorage, 100 },
        }
    },
    {
        GameType::Deathmatch, {
            { genie::ResourceType::FoodStorage, 20000 },
            { genie::ResourceType::WoodStorage, 20000 },
            { genie::ResourceType::StoneStorage, 5000 },
            { genie::ResourceType::GoldStorage, 10000 },
        }
    },
    {
        GameType::Regicide, {
            { genie::ResourceType::FoodStorage, 500 },
            { genie::ResourceType::WoodStorage, 500 },
            { genie::ResourceType::StoneStorage, 150 },
            { genie::ResourceType::GoldStorage, 0 },
        }
    },
};

GameState::GameState(const std::shared_ptr<SfmlRenderTarget> &renderTarget)
{
    m_unitManager = std::make_shared<UnitManager>();
    renderTarget_ = renderTarget;
    m_scenarioController = std::make_unique<ScenarioController>(this);

    EventManager::registerListener(this, EventManager::ResourceBought);
    EventManager::registerListener(this, EventManager::ResourceSold);
}

GameState::~GameState()
{
}

void GameState::setScenario(const std::shared_ptr<genie::ScnFile> &scenario)
{
    scenario_ = scenario;
}

bool GameState::init()
{
    TIME_THIS;
    if (!m_unitManager->init()) {
        return false;
    }

    // graphic 2962
    m_waypointFlag = AssetManager::Inst()->getSlp(3404);
    if (!m_waypointFlag) {
        WARN << "Failed to load waypoint animation";
    }

    map_ = std::make_shared<Map>();
    m_unitManager->setMap(map_);

    if (m_setupOverride) {
        m_setupOverride(*this);
    } else if (scenario_) {
        setupScenario();
    } else {
        setupGame();
    }

    map_->updateMapData();
    preparePathfinding();

    return true;
}

void GameState::preparePathfinding()
{
    // One graph for each kind of ground and size of the units that walk
    std::set<std::pair<int, int>> prepared;
    for (const Unit::Ptr &unit : m_unitManager->units()) {
        const genie::Unit *data = unit->data();
        if (!data || data->Speed <= 0.f) {
            continue;
        }
        const int clearance = pathfinding::HierarchicalGraph::requiredClearance(data->Size.x * Constants::TILE_SIZE_F, data->Size.y * Constants::TILE_SIZE_F);
        if (!prepared.emplace(data->TerrainRestriction, clearance).second) {
            continue;
        }
        pathfinding::PathfindingService::Inst().prepare(ActionMove::searchRulesFor(*unit, *map_));
    }
}

bool GameState::update(Time time)
{
    bool updated = false;

    updated = m_unitManager->update(time) || updated;
    if (m_scenarioController) {
        updated = m_scenarioController->update(time) || updated;
    }

    //game_server_->update();
    //game_client_->update();

    if (m_winRule == WinRule::Teams) {
        updateTeamResult();
        return updated;
    }
    if (m_winRule == WinRule::None) {
        return updated;
    }

    std::vector<Player::Ptr> playersAlive;
    for (const Player::Ptr &player : m_players) {
        if (player->alive) {
            playersAlive.push_back(player);
        }
    }

    if (playersAlive.size() == 1) {
        onPlayerWin(playersAlive[0]->playerId);
    }

//     TODO alliance win
//    if (!playersAlive.empty()) {
//        bool anyEnemiesAlive = false;
//        for (size_t i=0; i<playersAlive.size() - 1 && !anyEnemiesAlive; i++) {
//            for (size_t j=i+1; j < playersAlive.size(); j++) {
//                // are they allied both ways
//                if (playersAlive[i]->isAllied(playersAlive[j]->playerId) &&
//                        playersAlive[j]->isAllied(playersAlive[i]->playerId)) {
//                    continue;
//                }
//                anyEnemiesAlive = true;
//                break;
//            }
//        }
//    }

    return updated;
}

Player::Ptr GameState::player(size_t id)
{
    if (id >= m_players.size()) {
        WARN << "asked for invalid player id" << id << m_players.size();
        return nullptr;
    }
    return m_players[id];
}

void GameState::setHumanPlayer(const Player::Ptr &player)
{
    if (!player) {
        return;
    }
    m_humanPlayer = player;
    m_unitManager->setHumanPlayer(player);
}

void GameState::setPlayers(const std::vector<Player::Ptr> &players, const Player::Ptr &human)
{
    m_players = players;
    m_unitManager->setPlayers(m_players);
    setHumanPlayer(human);
}

void GameState::updateTeamResult()
{
    if (m_winningTeam >= 0) {
        return;
    }

    bool teamAlive[3] = { false, false, false };
    for (const Player::Ptr &player : m_players) {
        if (!player || player->playerId == UnitManager::GaiaID || player->playerId > m_teamSize * 2) {
            continue;
        }
        if (player->alive) {
            teamAlive[player->playerId <= m_teamSize ? 1 : 2] = true;
        }
    }

    if (teamAlive[1] && teamAlive[2]) {
        return;
    }

    m_winningTeam = teamAlive[1] ? 1 : (teamAlive[2] ? 2 : 0);
    const int humanTeam = m_humanPlayer && m_humanPlayer->playerId > m_teamSize ? 2 : 1;
    result = (m_winningTeam == humanTeam) ? Result::Won : Result::Lost;
}

void GameState::moveCameraTo(const MapPos &newTarget)
{
    if (!renderTarget_) {
        return; // no window (tests)
    }
    renderTarget_->camera()->setTargetPosition(newTarget);
}

void GameState::onPlayerWin(int playerId)
{
    DBG << "TODO: winner winner chicken dinner" << playerId;
    if (playerId == m_humanPlayer->playerId) {
        result = Result::Won;
    } else {
        result = Result::Lost;
    }
}

void GameState::onResourceBought(const genie::ResourceType type, const int amount)
{
    m_tradingPrices[type] = std::clamp(20, m_tradingPrices[type] + 2 * amount / 100, 9999);

    EventManager::tradingPriceChanged(type, m_tradingPrices[type]);
}

void GameState::onResourceSold(const genie::ResourceType type, const int amount)
{
    m_tradingPrices[type] = std::clamp(20, m_tradingPrices[type] - 2 * amount / 100, 9999);

    EventManager::tradingPriceChanged(type, m_tradingPrices[type]);
}

void GameState::setTradingPrice(const genie::ResourceType type, const int newPrice)
{
    m_tradingPrices[type] = newPrice;
    EventManager::tradingPriceChanged(type, m_tradingPrices[type]);
}

void GameState::setupScenario()
{
    TIME_THIS;
    DBG << "Setting up scenario:" << scenario_->scenarioInstructions;
    map_->create(scenario_->map);

    const genie::ScnMainPlayerData &playersData = scenario_->playerData;

    int humanPlayerId = 1;
    for (size_t playerNum = 0; playerNum < scenario_->enabledPlayerCount + 1; playerNum++) { // +1 for gaia
        Player::Ptr player;

        int realPlayerNum = 0;

        // player 0 is gaia, but the layout in the scn files is extremely confusing, so some data is at index 8
        if (playerNum == UnitManager::GaiaID) {
            realPlayerNum = 8;

            player = std::make_shared<Player>(playerNum, UnitManager::GaiaID, map_);
            player->civilization.setGaiaOverrideCiv(playersData.resourcesPlusPlayerInfo[realPlayerNum].civilizationID);
            player->name = "Gaia";
            player->playerColor = -1;
        } else {
            realPlayerNum = playerNum - 1;

            player = std::make_shared<Player>(playerNum, playersData.resourcesPlusPlayerInfo[realPlayerNum].civilizationID, map_);
            player->name = playersData.playerNames[realPlayerNum];
            player->playerColor = scenario_->players[realPlayerNum].playerColor;
        }

        const genie::ScnPlayerResources &resources = scenario_->playerResources[playerNum];
        player->setAvailableResource(genie::ResourceType::GoldStorage,  resources.gold);
        player->setAvailableResource(genie::ResourceType::FoodStorage,  resources.food);
        player->setAvailableResource(genie::ResourceType::WoodStorage,  resources.wood);
        player->setAvailableResource(genie::ResourceType::StoneStorage, resources.stone);
        player->setAvailableResource(genie::ResourceType::OreStorage,   resources.ore);
        player->setAvailableResource(genie::ResourceType::TradeGoods,   resources.goods);
        player->setAvailableResource(genie::ResourceType::CurrentPopulation, resources.popLimit);

        if (playersData.resourcesPlusPlayerInfo[realPlayerNum].isHuman) {
            if (m_humanPlayer) {
                WARN << "multiple human players defined" << m_humanPlayer->playerId << realPlayerNum;
            }
            m_humanPlayer = player;
            humanPlayerId = playerNum;
        }

        m_players.push_back(player);
    }

    if (!m_humanPlayer) {
        WARN << "no human player defined, setting to 1. player";
        m_humanPlayer = m_players[1];
    }
    m_unitManager->setPlayers(m_players);
    m_unitManager->setHumanPlayer(m_humanPlayer);

    for (size_t playerNum = 0; playerNum < scenario_->enabledPlayerCount + 1; playerNum++) { // +1 for gaia
        const Player::Ptr &player = m_players[playerNum];

        for (const genie::ScnUnit &scnunit : scenario_->playerUnits[playerNum].units) {
            MapPos unitPos((scnunit.positionY) * Constants::TILE_SIZE, (scnunit.positionX) * Constants::TILE_SIZE, scnunit.positionZ * DataManager::Inst().terrainBlock().ElevHeight);
            Unit::Ptr unit = UnitFactory::createUnit(scnunit.objectID, player, *m_unitManager);
            if (!unit) {
                WARN << "Failed to create unit";
                continue;
            }
            unit->spawnId = scnunit.spawnID;
            m_unitManager->add(unit, unitPos);

            unit->setAngle(scnunit.rotation - M_PI_2/2.);

            if (unit->renderer().frameCount()) {
                unit->renderer().setCurrentFrame(scnunit.initAnimationFrame % unit->renderer().frameCount());
            } else {
//                WARN << "invalid graphics";
            }
        }
    }

    MapPos cameraPos;
    if (scenario_->playerData.player1CameraX >= 0 &&  scenario_->playerData.player1CameraY >= 0) {
        cameraPos = MapPos(scenario_->playerData.player1CameraX * Constants::TILE_SIZE, scenario_->playerData.player1CameraY * Constants::TILE_SIZE);
    } else {
        cameraPos = MapPos (scenario_->players[humanPlayerId].initCameraX * Constants::TILE_SIZE, map_->pixelHeight() - scenario_->players[humanPlayerId].initCameraY * Constants::TILE_SIZE);
    }
    renderTarget_->camera()->setTargetPosition(cameraPos);

    m_scenarioController->setScenario(scenario_);
}

void GameState::setupGame()
{
    if (Config::Inst().isOptionSet(Config::GameSample)) {
        SampleGameFactory::Inst().setSampleFromAlias(Config::Inst().getValue(Config::GameSample));
    }
    SampleGamePtr sampleGameSetup = SampleGameFactory::Inst().createGameSetup(map_, m_unitManager);

    sampleGameSetup->setupMap();
    sampleGameSetup->setupActors(defaultStartingResources[m_gameType]);

    m_humanPlayer = sampleGameSetup->getHumanPlayer();
    m_unitManager->setHumanPlayer(m_humanPlayer);

    m_players.push_back(sampleGameSetup->getGaiaPlayer());
    for (const Player::Ptr &player : sampleGameSetup->players()) {
        m_players.push_back(player);
    }

    m_unitManager->setPlayers(m_players);
    sampleGameSetup->setupUnits();

    MapPos cameraPos(map_->pixelWidth() / 2.f, map_->pixelHeight()  / 2.f);
    sampleGameSetup->startCameraPosition(cameraPos);
    renderTarget_->camera()->setTargetPosition(cameraPos);
}
