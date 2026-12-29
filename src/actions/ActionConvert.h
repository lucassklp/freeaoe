#pragma once

#include "IAction.h"

#include <genie/dat/ActionType.h>

#include <functional>
#include <memory>
#include <unordered_map>

struct Unit;
using UnitPtr = std::shared_ptr<Unit>;

/// A monk converting an enemy unit: walk into range, then keep converting.
/// From 4 seconds on, every second there is a chance it succeeds, and at 10
/// seconds it always does. The unit then belongs to the monk's owner (not to
/// its team), and the monk needs to rest before it can convert again.
///
/// Buildings and other monks can't be converted (that needs Atonement and
/// Redemption, which are not implemented).
class ActionConvert : public IAction
{
public:
    static constexpr Time MinimumTime = 4000;
    static constexpr Time GuaranteedTime = 10000;
    static constexpr float ChancePerSecond = 0.28f;
    static constexpr Time RestTime = 60000;
    static constexpr float DefaultRange = 9.f; // tiles

    ActionConvert(const UnitPtr &monk, const Task &task);

    genie::ActionType taskType() const override { return genie::ActionType::Convert; }
    UnitState unitState() const override;
    UpdateResult update(Time time) override;

    enum class Refusal {
        None,
        Building,
        Monk,
        Ally,
        Resting,
    };
    /// Why the monk can't convert the target, or Refusal::None
    static Refusal canConvert(const UnitPtr &monk, const UnitPtr &target, const Time now);

    /// Seed for the conversion rolls, so a match can be reproduced
    static void setSeed(const uint32_t seed);

    /// Called after every successful conversion (the server logs and announces it)
    static std::function<void(const UnitPtr &monk, const UnitPtr &target, int previousOwner, int newOwner)> onConverted;

private:
    std::weak_ptr<Unit> m_target;
    Time m_startTime = 0;
    Time m_lastRoll = 0;
    bool m_converting = false;
};
