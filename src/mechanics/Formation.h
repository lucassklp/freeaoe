#pragma once

#include "core/Logger.h"
#include "core/Types.h"

#include <algorithm>
#include <array>
#include <limits>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct Unit;
class Map;
class ActionMove;

namespace genie {
class Unit;
}

namespace pathfinding {
struct SearchRules;
}

/// How a group of soldiers stands and walks, as in the formation buttons
enum class FormationType : uint8_t {
    /// Rows, melee in front, ranged behind them, monks and siege at the back
    Line = 0,
    /// A hollow square: melee outside, ranged inside, monks and siege in the middle
    Box = 1,
    /// Line, further apart and the rows shifted, against area damage
    Staggered = 2,
    /// Line split in two with a gap between the halves
    Flank = 3,
};
constexpr FormationType LastFormationType = FormationType::Flank;

/// One group order of soldiers moving together: they form up where they
/// are, turned to where they go, then march there at the speed of the
/// slowest of them, keeping the shape. Made by UnitManager::moveUnitsTo
/// and updated by the UnitManager, before the units.
///
/// A member leaves when it is given something else to do (a new order, an
/// attack it starts by itself), or dies. Only positions and ids decide
/// anything, so it plays out the same on any computer.
class Formation
{
public:
    /// The rows, from the front
    enum Rank : uint8_t {
        Front = 0, ///< melee
        Middle,    ///< ranged
        Back,      ///< monks and siege
        RankCount
    };

    enum class Phase {
        FormingUp,
        Marching,
        Done
    };

    using RankCounts = std::array<size_t, RankCount>;
    using RankSlots = std::array<std::vector<MapPos>, RankCount>;

    /// How long the ones in place wait for the others to form up, in ms
    static constexpr Time FormUpTimeout = 6000;

    /// Soldiers and monks that walk, but not ships
    static bool canJoin(const Unit &unit) noexcept;
    static Rank rankOf(const genie::Unit &data) noexcept;

    /// How far apart they stand, for the biggest of them: with room to walk
    /// between them, so the ones behind get to their places
    static float spacingFor(const float biggestRadius) noexcept { return 2.f * biggestRadius + std::max(12.f, biggestRadius); }

    /// Close to its place and not getting any closer for this long, in ms:
    /// there, as close as it gets (somebody is in the way)
    static constexpr Time StalledTime = 1500;

    /// Where the members of each rank stand, around (0, 0), with the front
    /// towards +x and the right towards +y. As many slots as counts says.
    static RankSlots layout(const FormationType type, const RankCounts &counts, const float spacing) noexcept;

    /// The offset turned to face that way (a map angle, 0 is +x)
    static MapPos rotated(const MapPos &offset, const float facing) noexcept;

    /// The slots around center, moved to where they can be stood on and
    /// walked to from the center (and not on top of each other)
    static std::vector<MapPos> placeSlots(const pathfinding::SearchRules &rules, Map &map, const MapPos &center, const std::vector<MapPos> &offsets, const float facing, const float spacing) noexcept;

    /// Starts moving them (at least two that canJoin()) to target in
    /// formation. facing is a map angle; without it, towards the target from
    /// where they are.
    static std::shared_ptr<Formation> create(const FormationType type, const std::vector<std::shared_ptr<Unit>> &units, const MapPos &target, const std::shared_ptr<Map> &map, const std::optional<float> facing = std::nullopt) noexcept;

    void update(const Time time) noexcept;

    /// Leaves the formation, the unit keeps doing what it does
    void remove(const Unit &unit) noexcept;
    bool contains(const Unit &unit) const noexcept;
    size_t memberCount() const noexcept;

    FormationType type() const noexcept { return m_type; }
    Phase phase() const noexcept { return m_phase; }
    bool isDone() const noexcept { return m_phase == Phase::Done; }
    const MapPos &target() const noexcept { return m_target; }
    float facing() const noexcept { return m_facing; }
    float marchSpeed() const noexcept { return m_marchSpeed; }
    float spacing() const noexcept { return m_spacing; }

    /// Where each member is to stand at the target, by unit id
    std::vector<std::pair<size_t, MapPos>> destinations() const noexcept;

private:
    Formation() = default;

    struct Member {
        std::weak_ptr<Unit> unit;
        size_t unitId = 0;
        Rank rank = Front;
        MapPos offset;
        float ownSpeed = 0.f;

        std::shared_ptr<ActionMove> move;
        MapPos destination;
        bool arrived = false;
        bool left = false;

        MapPos lastPosition;
        Time stalledSince = -1;
        /// Walks that failed or got stuck on the way, and were tried again
        int retries = 0;
        /// Where it walked by a tile or two ago, to back out to when stuck
        MapPos breadcrumb;
        MapPos lastCrumb;
        /// Backing out to the breadcrumb, then on to the destination
        bool backingOut = false;
        /// The walk that got stuck: who stood in its way is kept out of after
        std::shared_ptr<ActionMove> stuckMove;
    };

    /// How many times a member whose walk failed far from its place tries again
    static constexpr int MaxRetries = 3;
    /// Not moving at all for this long, in ms, far from its place: stuck
    static constexpr Time StuckTime = 4000;

    /// Checks who is still walking, who got there and who left
    void updateMembers(const Time time) noexcept;
    /// Backs out a bit and walks on, or gives up after MaxRetries
    void unstick(Member &member, const std::shared_ptr<Unit> &unit) noexcept;
    /// Walks to its place in the formation
    void walkToDestination(Member &member, const std::shared_ptr<Unit> &unit) noexcept;
    void formUp() noexcept;
    void march() noexcept;
    void keepPace() noexcept;
    void faceForward(Unit &unit) const noexcept;

    FormationType m_type = FormationType::Line;
    Phase m_phase = Phase::Done;
    std::weak_ptr<Map> m_map;
    MapPos m_target;
    MapPos m_formUpCenter;
    float m_facing = 0.f;
    float m_spacing = 0.f;
    float m_marchSpeed = 0.f;
    Time m_phaseStarted = -1;
    std::vector<Member> m_members;
};

inline LogPrinter operator <<(LogPrinter os, const FormationType type)
{
    const char *separator = os.separator;
    os.separator = "";

    os << "FormationType::";
    switch(type) {
    case FormationType::Line: os << "Line"; break;
    case FormationType::Box: os << "Box"; break;
    case FormationType::Staggered: os << "Staggered"; break;
    case FormationType::Flank: os << "Flank"; break;
    default: os << "Unknown" << std::to_string(int(type)); break;
    }

    os << separator;
    os.separator = separator;

    return os;
}
