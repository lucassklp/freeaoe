#pragma once

#include <stddef.h>
#include <memory>
#include <string>
#include <vector>

#include "Entity.h"
#include "Unit.h"
#include "core/ResourceMap.h"
#include "core/Types.h"

class UnitManager;
struct Player;

namespace genie {
class Tech;
class Unit;
}

struct Building : public Unit
{
    typedef std::shared_ptr<Building> Ptr;

    Building(const genie::Unit &data_, const std::shared_ptr<Player> &player, UnitManager &unitManager);
    ~Building();

    std::vector<std::weak_ptr<Unit>> garrisonedUnits;
    int constructors = 0;

    bool ungarrison(const std::shared_ptr<Unit> &unit);

    static std::shared_ptr<Building> fromUnit(const Unit::Ptr &unit) noexcept;
    static std::shared_ptr<Building> fromUnit(const std::weak_ptr<Unit> &unit) noexcept;

    bool enqueueProduceUnit(const genie::Unit *data) noexcept;
    bool enqueueProduceResearch(const genie::Tech *data) noexcept;
    void abortProduction(size_t index) noexcept;
    size_t productionQueueLength() const noexcept { return m_productionQueue.size() + (m_currentProduct != nullptr ? 1 : 0); }

    bool isResearching() const noexcept { return m_currentProduct && m_currentProduct->type == Product::Research; }
    bool isResearchQueued(const genie::Tech *tech) const noexcept;
    bool isProducing() const noexcept { return productionQueueLength() > 0; }
    int productIcon(size_t index) noexcept;
    bool productIsResearch(size_t index) const noexcept;
    void checkConstructionDone() noexcept { applyBuildingTechs(); }
    std::string currentProductName() noexcept;
    float productionProgress() const noexcept;
    /// Unit id or tech id of what is being produced now, -1 when idle
    int currentProductId() const noexcept;

    bool update(Time time) noexcept override;

    void setPosition(const MapPos &pos, const bool initial = false) override;

    /// Where the trained units walk to after they come out
    void setGatherPoint(const MapPos &pos) noexcept { m_gatherPoint = pos; m_hasGatherPoint = true; }
    bool hasGatherPoint() const noexcept { return m_hasGatherPoint; }
    const MapPos &gatherPoint() const noexcept { return m_gatherPoint; }

    static bool canPlace(const MapPos &pos, const MapPtr &map, const genie::Unit *data);

private:
    MapPos m_gatherPoint;
    bool m_hasGatherPoint = false;

    /// The "building X built" techs (needed for the ages etc.), only once it is done
    void applyBuildingTechs() noexcept;

    /// Closest free spot just outside the building, for new units
    MapPos findSpawnPosition(const genie::Unit &unitData) const noexcept;
    bool m_buildingTechsApplied = false;

    float productionTime() const noexcept;

    /// Gates open while units of their owner are next to them: the door is an
    /// annex, and the data has an open and a closed unit for it
    bool updateGate(const Time time) noexcept;
    bool gateHasOwnUnitClose() const noexcept;
    bool m_gateOpen = false;
    Time m_gateLastUsed = 0;
    /// What the open door was drawn on, a new graphic (e. g. a new age) is closed again
    const void *m_gateSprite = nullptr;
    /// The door annex is on the map and drawn too, so it opens with the gate
    const genie::Unit *m_closedDoor = nullptr;

    void finalizeUnit() noexcept;
    void finalizeResearch() noexcept;
    void attemptStartProduction() noexcept;

    struct Product {
        enum {
            Unit,
            Research
        } type;

        ResourceMap cost;

        union {
            const genie::Unit *unit = nullptr;
            const genie::Tech *tech;
        };
    };

    std::vector<std::unique_ptr<Product>> m_productionQueue;
    float m_productionProgress = 0.f;

    std::unique_ptr<Product> m_currentProduct;

    Time m_lastUpdateTime = 0;
};

