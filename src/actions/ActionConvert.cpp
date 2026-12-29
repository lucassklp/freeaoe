#include "ActionConvert.h"

#include "ActionMove.h"

#include "core/Constants.h"
#include "core/Logger.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitManager.h"

#include <genie/dat/Unit.h>
#include <genie/dat/UnitCommand.h>

#include <random>

namespace {
std::mt19937 &rng()
{
    static std::mt19937 generator(1);
    return generator;
}

/// When each monk (by entity id) converted last
std::unordered_map<size_t, Time> &lastConversions()
{
    static std::unordered_map<size_t, Time> times;
    return times;
}
}

std::function<void(const UnitPtr &, const UnitPtr &, int, int)> ActionConvert::onConverted;

void ActionConvert::setSeed(const uint32_t seed)
{
    rng().seed(seed);
}

ActionConvert::ActionConvert(const UnitPtr &monk, const Task &task) :
    IAction(IAction::Type::Convert, monk, task),
    m_target(task.target)
{
}

IAction::UnitState ActionConvert::unitState() const
{
    return m_converting ? IAction::Working : IAction::Idle;
}

ActionConvert::Refusal ActionConvert::canConvert(const UnitPtr &monk, const UnitPtr &target, const Time now)
{
    if (target->isBuilding()) {
        return Refusal::Building;
    }
    if (target->data()->Class == genie::Unit::Monk) {
        return Refusal::Monk;
    }

    Player::Ptr owner = monk->player().lock();
    if (!owner || owner->isAllied(target->playerId())) {
        return Refusal::Ally;
    }

    const std::unordered_map<size_t, Time>::const_iterator it = lastConversions().find(monk->id);
    if (it != lastConversions().end() && now - it->second < RestTime) {
        return Refusal::Resting;
    }
    return Refusal::None;
}

IAction::UpdateResult ActionConvert::update(Time time)
{
    UnitPtr monk = m_unit.lock();
    if (!monk || !monk->isAlive()) {
        return UpdateResult::Completed;
    }

    UnitPtr target = m_target.lock();
    if (!target || !target->isAlive() || target->garrisonedIn.lock()) {
        m_converting = false;
        return UpdateResult::Completed;
    }

    if (canConvert(monk, target, time) != Refusal::None) {
        m_converting = false;
        return UpdateResult::Failed;
    }

    float range = DefaultRange;
    if (m_task.data && m_task.data->WorkRange > 0) {
        range = m_task.data->WorkRange;
    }

    const float distance = monk->distanceTo(target) / Constants::TILE_SIZE;
    if (distance > range) {
        if (!monk->data()->Speed) {
            return UpdateResult::Failed;
        }
        m_converting = false;
        std::shared_ptr<ActionMove> moveAction = ActionMove::moveUnitTo(monk, target);
        moveAction->maxDistance = range * Constants::TILE_SIZE;
        monk->actions.prependAction(moveAction);
        return UpdateResult::NotUpdated;
    }

    monk->setAngle(monk->position().toScreen().angleTo(target->position().toScreen()));

    // The conversion time only counts while the monk is in range: walking
    // after a target that ran away starts the conversion over
    if (!m_converting) {
        m_converting = true;
        m_startTime = time;
        m_lastRoll = time;
        return UpdateResult::Updated;
    }

    const Time elapsed = time - m_startTime;
    bool converted = elapsed >= GuaranteedTime;
    if (!converted && elapsed >= MinimumTime && time - m_lastRoll >= 1000) {
        m_lastRoll = time;
        converted = std::uniform_real_distribution<float>(0.f, 1.f)(rng()) < ChancePerSecond;
    }

    if (!converted) {
        return UpdateResult::NotUpdated;
    }

    Player::Ptr newOwner = monk->player().lock();
    REQUIRE(newOwner, return UpdateResult::Failed);

    const int previousOwner = target->playerId();
    DBG << monk->debugName << "converted" << target->debugName << "from" << previousOwner << "to" << newOwner->playerId;

    target->actions.clearActionQueue();
    target->setPlayer(newOwner);
    lastConversions()[monk->id] = time;
    m_converting = false;

    if (onConverted) {
        onConverted(monk, target, previousOwner, newOwner->playerId);
    }

    return UpdateResult::Completed;
}
