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

#pragma once

#include "IState.h"

#include "core/ResourceMap.h"

#include "global/EventListener.h"

#include <functional>
#include <memory>
#include <vector>
#include <unordered_map>

struct Player;
class Map;
class UnitManager;
class ScenarioController;

using MapPtr = std::shared_ptr<Map>;

namespace genie {
class ScnFile;
class SlpFile;
typedef std::shared_ptr<SlpFile> SlpFilePtr;
}

struct Player;
using PlayerPtr = std::shared_ptr<Player>;

enum class GameType {
    Default,
    HighResource,
    MediumResource,
    KingOfTheHill,
    Deathmatch,
    SuddenDeath,
    Regicide,
    WonderRace
};

namespace sf {
class RenderTarget;
}
class SfmlRenderTarget;

//------------------------------------------------------------------------------
/// State where the game is processed
//
class GameState : public IState, public EventListener
{
public:
    enum class Result {
        Won,
        Lost,
        Running // meh names
    } result = Result::Running;


    static std::unordered_map<GameType, ResourceMap> defaultStartingResources;

    GameState(const std::shared_ptr<SfmlRenderTarget> &renderTarget);
    virtual ~GameState();

    void setScenario(const std::shared_ptr<genie::ScnFile> &scenario);
    void setGameType(const GameType &type) { m_gameType = type; }

    bool init() override;

    bool update(Time time) override;

    const std::shared_ptr<Player> &humanPlayer() { return m_humanPlayer; }

    std::shared_ptr<Player> player(size_t id);

    /// Indexed by player id, 0 is gaia
    const std::vector<std::shared_ptr<Player>> &players() const { return m_players; }

    /// Whose view the screen shows (the server spectator switches between players)
    void setHumanPlayer(const std::shared_ptr<Player> &player);

    enum class WinRule {
        LastPlayerStanding,
        /// Two teams of teamSize players, ids 1..N against N+1..2N; a team wins when every player of the other is out
        Teams,
        /// Someone else decides (network client, the server sends the result)
        None
    };
    void setWinRule(const WinRule rule, const int teamSize = 1) { m_winRule = rule; m_teamSize = teamSize; }
    /// 1 or 2 once a team won, 0 if every team lost at the same time, -1 while running
    int winningTeam() const { return m_winningTeam; }

    /// Replaces the scenario or sample game setup (network client, which gets everything from the server)
    void setSetupOverride(const std::function<void(GameState &)> &setup) { m_setupOverride = setup; }
    /// For the setup override: players indexed by id (gaia first), and whose view to show
    void setPlayers(const std::vector<std::shared_ptr<Player>> &players, const std::shared_ptr<Player> &human);

    const std::shared_ptr<UnitManager> &unitManager() { return m_unitManager; }
    const MapPtr &map() const { return map_; }

    void moveCameraTo(const MapPos &newTarget);

    void onPlayerWin(int playerId);
    const std::unique_ptr<ScenarioController> &scenarioController() const { return m_scenarioController; }

    int sellPrice(const genie::ResourceType type) { return (0.7 * m_tradingPrices[type]); }
    int buyPrice(const genie::ResourceType type) { return (1.3 * m_tradingPrices[type]); }

    void onResourceBought(const genie::ResourceType type, const int amount) override;
    void onResourceSold(const genie::ResourceType type, const int amount) override;

    void setTradingPrice(const genie::ResourceType type, const int newPrice);

private:
    void setupScenario();
    void setupGame();
    void updateTeamResult();
    /// Starts building the graphs for long paths of the units there are
    void preparePathfinding();

    GameState(const GameState &other) = delete;

    std::shared_ptr<SfmlRenderTarget> renderTarget_;

    std::shared_ptr<UnitManager> m_unitManager;

    MapPtr map_;

    std::shared_ptr<genie::ScnFile> scenario_;

    std::shared_ptr<genie::SlpFile> m_waypointFlag;

    std::shared_ptr<Player> m_humanPlayer;
    std::vector<std::shared_ptr<Player>> m_players;

    GameType m_gameType = GameType::Default;

    WinRule m_winRule = WinRule::LastPlayerStanding;
    int m_teamSize = 1;
    int m_winningTeam = -1;
    std::function<void(GameState &)> m_setupOverride;

    std::unique_ptr<ScenarioController> m_scenarioController;

    std::unordered_map<genie::ResourceType, int> m_tradingPrices = {
        { genie::ResourceType::FoodStorage, 100 },
        { genie::ResourceType::WoodStorage, 100 },
        { genie::ResourceType::StoneStorage, 100 }
    };
};

