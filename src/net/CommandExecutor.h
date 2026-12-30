#pragma once

#include "NetProtocol.h"

#include <memory>
#include <string>
#include <vector>

class GameState;
struct Unit;

namespace net {

class TeamVision;

/// Checks and runs the commands players send.
///
/// Every command is checked against the state of the game when it runs, not
/// when it was sent: a unit converted a moment ago already belongs to the new
/// owner, and its old owner gets not_owner.
///
/// Refusals:
///  - not_owner: a unit or building in the command is not the player's own (allied ones included)
///  - target_not_visible: the target is not in sight of the player's team (no probing the fog)
///  - friendly_target: attacking or converting an ally
///  - cant_afford, invalid_position, invalid_type, no_task, not_available, cant_convert
class CommandExecutor
{
public:
    CommandExecutor(GameState &state, const TeamVision &vision);

    struct Result {
        ResultCode code = ResultCode::Ok;
        uint32_t createdId = 0;
        std::string detail;
    };

    /// now is the game clock, as passed to GameState::update()
    Result execute(const int playerId, const CommandMsg &command, const int64_t now);

    std::shared_ptr<Unit> findUnit(const uint32_t id) const;

private:
    Result ownUnits(const int playerId, const std::vector<uint32_t> &ids, std::vector<std::shared_ptr<Unit>> &units, const bool allowGarrisoned = false) const;
    Result ownBuilding(const int playerId, const uint32_t id, std::shared_ptr<Unit> &building) const;

    Result move(const int playerId, const CommandMsg &command);
    Result actOn(const int playerId, const CommandMsg &command);
    Result build(const int playerId, const CommandMsg &command);
    Result train(const int playerId, const CommandMsg &command);
    Result research(const int playerId, const CommandMsg &command);
    Result stop(const int playerId, const CommandMsg &command);
    Result stance(const int playerId, const CommandMsg &command);
    Result formation(const int playerId, const CommandMsg &command);
    Result garrison(const int playerId, const CommandMsg &command);
    Result ungarrison(const int playerId, const CommandMsg &command);
    Result deleteUnits(const int playerId, const CommandMsg &command);
    Result resign(const int playerId);

    GameState &m_state;
    const TeamVision &m_vision;
    int64_t m_now = 0;
};

} // namespace net
