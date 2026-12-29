#pragma once

#include "NetProtocol.h"

#include <memory>
#include <vector>

class GameState;
struct Unit;
struct VisibilityMap;

namespace net {

/// What one team sees. A tile is visible (or explored) for a player when it
/// is visible (or explored) for any player of the same team.
///
/// The per player VisibilityMaps stay as they are, driven by the units; the
/// team view is computed from them when needed.
class TeamVision
{
public:
    TeamVision(GameState &state, const int teamSize);

    /// Straight from the players' maps, always current
    TileVisibility tile(const int team, const int tileX, const int tileY) const;

    /// Whether the team sees the unit right now: own and allied units always,
    /// others when they stand on a visible tile (any tile of a building)
    bool seesUnit(const int team, const std::shared_ptr<Unit> &unit) const;

    /// Like seesUnit(), but buildings and gaia objects that don't move only need
    /// an explored tile, they are remembered under the fog
    bool knowsUnit(const int team, const std::shared_ptr<Unit> &unit) const;

    /// The whole team view, cols * rows tiles, row major, TileVisibility values
    std::vector<uint8_t> tiles(const int team) const;

    /// Copies a team view into a map used for rendering
    static void apply(const std::vector<uint8_t> &tiles, const int cols, const int rows, VisibilityMap &target);

    int teamSize() const { return m_teamSize; }

private:
    GameState &m_state;
    const int m_teamSize;
};

/// Builds the snapshot for one player, with only what its team can see:
///  - own units with every field (actions, production queue, carried resources);
///  - allied units always, but only what is visible on screen;
///  - enemy and gaia units only on tiles the team sees right now, visual fields only;
///  - the player's own resources, population and research, nobody else's.
class SnapshotBuilder
{
public:
    SnapshotBuilder(GameState &state, const TeamVision &vision);

    /// teamTiles is TeamVision::tiles() for the player's team, computed once per tick
    SnapshotMsg build(const int playerId, const std::vector<uint8_t> &teamTiles) const;

    static bool isRemembered(const std::shared_ptr<Unit> &unit);

private:
    void fillUnit(const std::shared_ptr<Unit> &unit, const bool own, SnapshotUnit &out) const;

    GameState &m_state;
    const TeamVision &m_vision;
};

} // namespace net
