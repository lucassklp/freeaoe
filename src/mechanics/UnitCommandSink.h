#pragma once

#include "core/Types.h"

#include <memory>
#include <vector>

struct Unit;

/// Receives the orders a player gives in the UI, instead of the UI changing
/// the game directly. Set on the UnitManager when the game is a network client:
/// the orders go to the server, which validates and executes them.
///
/// Without a sink (single player) the UI keeps changing the game directly.
class IUnitCommandSink
{
public:
    virtual ~IUnitCommandSink() = default;

    using Units = std::vector<std::shared_ptr<Unit>>;

    virtual void move(const Units &units, const MapPos &position) = 0;
    /// Do whatever fits on the target: attack, gather, build, garrison, convert
    virtual void actOn(const Units &units, const std::shared_ptr<Unit> &target) = 0;
    virtual void build(const Units &builders, const int unitType, const MapPos &position, const int orientation) = 0;
    virtual void train(const std::shared_ptr<Unit> &building, const int unitType) = 0;
    virtual void research(const std::shared_ptr<Unit> &building, const int techId) = 0;
    virtual void stop(const Units &units) = 0;
    virtual void setStance(const Units &units, const int stance) = 0;
    /// A FormationType: they get it, and form up in it
    virtual void setFormation(const Units &units, const int formation) = 0;
    virtual void garrison(const Units &units, const std::shared_ptr<Unit> &target) = 0;
    virtual void ungarrison(const std::shared_ptr<Unit> &building, const std::shared_ptr<Unit> &unit) = 0;
    virtual void deleteUnits(const Units &units) = 0;
};
