#pragma once

#include "IAction.h"

struct Unit;
using UnitPtr = std::shared_ptr<Unit>;

#include <genie/dat/ActionType.h>

#include <memory>

class ActionAttack : public IAction
{
public:
    ActionAttack(const UnitPtr &attacker, const Task &task);
    ActionAttack(const UnitPtr &attacker, const MapPos &targetPos, const Task &task);

    genie::ActionType taskType() const override { return genie::ActionType::Attack; }
    UnitState unitState() const override;
    UpdateResult update(Time time) override;

private:
    void spawnMissiles(const UnitPtr &source, const int unitId, const UnitPtr &targetUnit);
    bool unitFiresMissiles(const UnitPtr &unit);
    int missilesUnitCanFire(const UnitPtr &source);

    MapPos m_targetPosition;
    std::weak_ptr<Unit> m_targetUnit;
    bool m_firing = false;
    bool m_attackGround = false;

    /// Animals (e. g. the boar) go back to where they were when they lose their target
    void returnHome(const UnitPtr &unit);
    MapPos m_homePosition;
    bool m_returnsHome = false;
    float m_frameDelay = 0.f;

    /// How long a swing takes: the unit stays where it is meanwhile, even
    /// if the target walks away
    float m_swingTime = 0.f;
    bool m_swung = false;
};
