#include "Building.h"
#include "global/Config.h"

#include <genie/Types.h>
#include <genie/dat/Research.h>
#include <genie/dat/TerrainRestriction.h>
#include <genie/dat/Unit.h>
#include <genie/dat/unit/../ResourceUsage.h>
#include <genie/dat/unit/Creatable.h>
#include <genie/dat/Graphic.h>
#include "render/GraphicRender.h"
#include <stdint.h>
#include <algorithm>
#include <limits>
#include <cmath>
#include <utility>

#include "Map.h"
#include "MapTile.h"
#include "Player.h"
#include "UnitFactory.h"
#include "audio/AudioPlayer.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "mechanics/Civilization.h"
#include "mechanics/UnitManager.h"
#include "resource/DataManager.h"
#include "resource/LanguageManager.h"

Building::Building(const genie::Unit &data_, const std::shared_ptr<Player> &player_, UnitManager &unitManager) :
    Unit(data_, player_, unitManager, Entity::Type::Building)
{

}

Building::~Building()
{
    Player::Ptr owner = player().lock();
    if (owner) {
        for (const std::unique_ptr<Product> &toAbort : m_productionQueue) {
            for (const std::pair<const genie::ResourceType, float> &cost : toAbort->cost) {
                owner->addResource(cost.first, cost.second);
            }
        }
        m_productionQueue.clear();
    }
}

bool Building::ungarrison(const std::shared_ptr<Unit> &unit)
{
    std::vector<std::weak_ptr<Unit>>::iterator it = garrisonedUnits.begin();
    for (; it != garrisonedUnits.end(); it++) {
        Unit::Ptr garrisoned = it->lock();
        if (!garrisoned) {
            WARN << "we have dead garrisoned";
            it = garrisonedUnits.erase(it);
            continue;
        }

        if (garrisoned == unit) {
            // TOOD: find a nice position to put the unit
            // Works ish because the unit preserves the position it was at when getting garrisoned
            unit->garrisonedIn.reset();
            it = garrisonedUnits.erase(it);
            return true;
        }
    }

    return false;
}

std::shared_ptr<Building> Building::fromUnit(const Unit::Ptr &unit) noexcept
{
    if (!unit) {
        return nullptr;
    }

    if (!unit->isBuilding()) {
        return nullptr;
    }
    return std::static_pointer_cast<Building>(unit);
}

std::shared_ptr<Building> Building::fromUnit(const std::weak_ptr<Unit> &unit) noexcept
{
    return fromUnit(unit.lock());
}

bool Building::enqueueProduceUnit(const genie::Unit *data) noexcept
{
    if (!data) {
        WARN << "trying to enqueue null unit";
        return false;
    }

    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "building owner went away";
        return false;
    }

    if (!owner->canAffordUnit(data->ID)) { // also checks housing TODO: make this more obvious
        WARN << "Can't afford" << data->Name
             << "headroom" << owner->resourcesAvailable(genie::ResourceType::PopulationHeadroom)
             << "used" << owner->resourcesUsed(genie::ResourceType::PopulationHeadroom)
             << "wood" << owner->resourcesAvailable(genie::ResourceType::WoodStorage)
             << "gold" << owner->resourcesAvailable(genie::ResourceType::GoldStorage);
        return false;
    }

    DBG << debugName << "enqueueing production of unit" << data->Name;

    std::unique_ptr<Product> product = std::make_unique<Product>();
    product->type = Product::Unit;
    product->unit = data;

    for (const genie::Resource<short, short> &cost : data->Creatable.ResourceCosts) {
        if (!cost.Paid) {
            continue;
        }

        const genie::ResourceType type = genie::ResourceType(cost.Type);
        owner->removeResource(type, cost.Amount);
        product->cost[type] = cost.Amount;
    }

    m_productionQueue.push_back(std::move(product));

    if (!m_currentProduct) {
        attemptStartProduction();
    }


    return true;
}

bool Building::enqueueProduceResearch(const genie::Tech *data) noexcept
{
    if (!data) {
        WARN << "trying to enqueue null unit";
        return false;
    }

    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "building owner went away";
        return false;
    }

    std::unique_ptr<Product> product = std::make_unique<Product>();
    product->type = Product::Research;
    product->tech = data;

    for (const genie::Resource<int16_t, int8_t> &cost : data->ResourceCosts) {
        if (!cost.Paid) {
            continue;
        }

        const genie::ResourceType type = genie::ResourceType(cost.Type);
        if (owner->resourcesAvailable(type) < cost.Amount) {
            return false;
        }
    }

    for (const genie::Resource<int16_t, int8_t> &r : data->ResourceCosts) {
        if (!r.Paid) {
            continue;
        }

        const genie::ResourceType type = genie::ResourceType(r.Type);

        owner->removeResource(type, r.Amount);
        product->cost[type] = r.Amount;
    }

    m_productionQueue.push_back(std::move(product));

    if (!m_currentProduct) {
        attemptStartProduction();
    }

    return true;
}

void Building::abortProduction(size_t index) noexcept
{
    if (m_currentProduct) {
        if (index == 0) {
            m_currentProduct.reset();
            return;

        }
        index--;
    }


    if (index >= m_productionQueue.size()) {
        WARN << "index for abort" << index << "is out of range" << m_productionQueue.size();
        return;
    }

    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "building owner went away";
        return;
    }
    const Product &toAbort = *m_productionQueue.at(index);

    for (const std::pair<const genie::ResourceType, float> &cost : toAbort.cost) {
        owner->addResource(cost.first, cost.second);
    }

    m_productionQueue.erase(m_productionQueue.begin() + index);
}

float Building::productionProgress() const noexcept
{
    if (!m_currentProduct) {
        return 0;
    }

    const float maximum = productionTime();

    return std::min(m_productionProgress / maximum, 1.f);
}

int Building::productIcon(size_t index) noexcept
{
    if (m_currentProduct) {
        if (index == 0) {
            if (m_currentProduct->type == Product::Unit) {
                return m_currentProduct->unit->IconID;
            } else {
                return m_currentProduct->tech->IconID;
            }
        }

        index--;
    }


    if (index >= m_productionQueue.size()) {
        WARN << "index for abort" << index << "is out of range" << m_productionQueue.size();
        return 0;
    }

    if (m_productionQueue[index]->type == Product::Unit) {
        return m_productionQueue[index]->unit->IconID;
    } else {
        return m_productionQueue[index]->tech->IconID;
    }
}

int Building::currentProductId() const noexcept
{
    if (!m_currentProduct) {
        return -1;
    }
    if (m_currentProduct->type == Product::Unit) {
        return m_currentProduct->unit->ID;
    }
    Player::Ptr owner = m_player.lock();
    return owner ? owner->civilization.techId(m_currentProduct->tech) : -1;
}

bool Building::productIsResearch(size_t index) const noexcept
{
    if (m_currentProduct) {
        if (index == 0) {
            return m_currentProduct->type == Product::Research;
        }
        index--;
    }
    if (index >= m_productionQueue.size()) {
        return false;
    }
    return m_productionQueue[index]->type == Product::Research;
}

std::string Building::currentProductName() noexcept
{
    if (!m_currentProduct) {
        if (m_productionQueue.empty()) {
            return "";
        }
        if (m_productionQueue.front()->type == Product::Unit) {
            return LanguageManager::Inst()->getString(m_productionQueue.front()->unit->LanguageDLLName);
        } else {
            return LanguageManager::Inst()->getString(m_productionQueue.front()->tech->LanguageDLLName);
        }
    }

    if (m_currentProduct->type == Product::Unit) {
        return LanguageManager::Inst()->getString(m_currentProduct->unit->LanguageDLLName);
    } else {
        return LanguageManager::Inst()->getString(m_currentProduct->tech->LanguageDLLName);
    }
}



void Building::applyBuildingTechs() noexcept
{
    if (m_buildingTechsApplied || creationProgress() < 1.f) {
        return;
    }
    Player::Ptr owner = player().lock();
    if (!owner) {
        return;
    }
    m_buildingTechsApplied = true;

    owner->applyResearch(data()->Building.TechID);
    for (const Annex &annex : annexes) {
        if (annex.unit) {
            owner->applyResearch(annex.unit->data()->Building.TechID);
        }
    }
}

bool Building::gateHasOwnUnitClose() const noexcept
{
    const MapPtr map = this->map();
    if (!map) {
        return false;
    }

    // Right at the gate, or a step away from it
    const MapPos center = position();
    const float reachX = (data()->Size.x + 1.f) * Constants::TILE_SIZE_F;
    const float reachY = (data()->Size.y + 1.f) * Constants::TILE_SIZE_F;
    const int firstColumn = std::max(int((center.x - reachX) / Constants::TILE_SIZE_F) - 1, 0);
    const int lastColumn = std::min(int((center.x + reachX) / Constants::TILE_SIZE_F) + 1, map->columnCount() - 1);
    const int firstRow = std::max(int((center.y - reachY) / Constants::TILE_SIZE_F) - 1, 0);
    const int lastRow = std::min(int((center.y + reachY) / Constants::TILE_SIZE_F) + 1, map->rowCount() - 1);

    for (int row = firstRow; row <= lastRow; row++) {
        for (int column = firstColumn; column <= lastColumn; column++) {
            for (const std::weak_ptr<Entity> &entity : map->entitiesAt(column, row)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || other->playerId() != playerId() || !other->isAlive() || other->data()->Speed <= 0.f ||
                        other->data()->Type >= genie::Unit::BuildingType) {
                    continue;
                }
                const MapPos pos = other->position();
                const float radius = other->data()->Size.x * Constants::TILE_SIZE_F;
                if (std::abs(pos.x - center.x) < reachX + radius && std::abs(pos.y - center.y) < reachY + radius) {
                    return true;
                }
            }
        }
    }
    return false;
}

namespace {

/// The open door for a closed one: the data has e. g. GTAA3 turn into GTAB2,
/// the open door of the age before, so look for GTAB3 first
const genie::Unit *openDoorFor(const genie::Unit &closed, const Civilization &civilization)
{
    const std::string &name = closed.Name;
    if (name.size() >= 4 && name[3] == 'A') {
        std::string openName = name;
        openName[3] = 'B';
        for (size_t id = 0; id < civilization.unitCount(); id++) {
            const genie::Unit &candidate = civilization.unitData(uint32_t(id));
            if (candidate.Class == genie::Unit::Gate && candidate.Name == openName) {
                return &candidate;
            }
        }
    }
    if (closed.Building.TransformUnit < 0) {
        return nullptr;
    }
    return &civilization.unitData(uint32_t(closed.Building.TransformUnit));
}

/// Which graphics to draw the open door with: the door and its parts
std::vector<std::pair<int, int>> doorGraphics(const genie::Unit &closed, const genie::Unit &open)
{
    std::vector<std::pair<int, int>> replacements;
    const int closedGraphic = closed.StandingGraphic.first;
    const int openGraphic = open.StandingGraphic.first;
    if (closedGraphic < 0 || openGraphic < 0) {
        return replacements;
    }
    replacements.emplace_back(closedGraphic, openGraphic);
    const std::vector<genie::GraphicDelta> &closedParts = DataManager::Inst().getGraphic(closedGraphic).Deltas;
    const std::vector<genie::GraphicDelta> &openParts = DataManager::Inst().getGraphic(openGraphic).Deltas;
    for (size_t i = 0; i < closedParts.size() && i < openParts.size(); i++) {
        if (closedParts[i].GraphicID >= 0 && openParts[i].GraphicID >= 0) {
            replacements.emplace_back(closedParts[i].GraphicID, openParts[i].GraphicID);
        }
    }
    return replacements;
}

} // namespace

bool Building::updateGate(const Time time) noexcept
{
    static constexpr Time CloseDelay = 1000; // so it doesn't flap while the units go through

    if (creationProgress() < 1.f || !isAlive()) {
        return false;
    }
    const Player::Ptr owner = player().lock();
    if (!owner) {
        return false;
    }

    // The gate is drawn twice: its own graphic has the door as some of its
    // parts, and the door annex is on the map and drawn over it. Both have to
    // show the same door, or it looks open and closed at once
    Unit *doorAnnex = nullptr;
    for (const Annex &annex : annexes) {
        const genie::Unit *door = annex.unit ? annex.unit->data() : nullptr;
        if (door && door->Class == genie::Unit::Gate && door->Building.TransformUnit >= 0) {
            doorAnnex = annex.unit.get();
            break;
        }
    }
    if (!doorAnnex) {
        return false;
    }
    // While it is open the annex has the open door, so the closed one is kept
    // aside. An upgrade (fortified walls) can't make it stale: buildings are
    // upgraded in place, in the same unit data it points to
    const genie::Unit &closed = m_gateOpen && m_closedDoor ? *m_closedDoor : *doorAnnex->data();

    // Drawn anew (e. g. the next age): the gate is closed again, so the door too
    if (m_gateOpen && renderer().sprite().get() != m_gateSprite) {
        doorAnnex->setUnitData(closed);
        m_gateOpen = false;
        m_closedDoor = nullptr;
    }

    if (gateHasOwnUnitClose()) {
        m_gateLastUsed = time;
    }
    const bool open = m_gateLastUsed > 0 && time - m_gateLastUsed < CloseDelay;
    if (open == m_gateOpen) {
        return false;
    }

    const genie::Unit *openDoor = openDoorFor(closed, owner->civilization);
    if (!openDoor) {
        return false;
    }
    std::vector<std::pair<int, int>> replacements = doorGraphics(closed, *openDoor);
    if (open) {
        m_closedDoor = &closed;
        doorAnnex->setUnitData(*openDoor);
    } else {
        for (std::pair<int, int> &replacement : replacements) {
            std::swap(replacement.first, replacement.second);
        }
        doorAnnex->setUnitData(closed);
        m_closedDoor = nullptr;
    }
    renderer().replaceDeltaGraphics(replacements);
    m_gateOpen = open;
    m_gateSprite = renderer().sprite().get();
    return true;
}

float Building::productionTime() const noexcept
{
    if (!m_currentProduct) {
        return 0;
    }
    if (m_currentProduct->type == Product::Unit) {
        return m_currentProduct->unit->Creatable.TrainTime;
    }

    if (Config::fastTest()) {
        Player::Ptr owner = player().lock();
        const int techId = owner ? owner->civilization.techId(m_currentProduct->tech) : -1;
        if (techId == 101 || techId == 102 || techId == 103) { // the ages
            return 5.f * 1.5f; // progress runs at 1.5 per real second
        }
    }

    return m_currentProduct->tech->ResearchTime;
}

bool Building::update(Time time) noexcept
{
    applyBuildingTechs();

    garrisonedUnits.erase(std::remove_if(garrisonedUnits.begin(), garrisonedUnits.end(),
                                         [](const std::weak_ptr<Unit> &garrisoned) { return garrisoned.expired(); }),
                          garrisonedUnits.end());

    const Time deltaTime = time - m_lastUpdateTime;
    m_lastUpdateTime = time;

    bool updated = Unit::update(time);

    if (data()->Class == genie::Unit::Gate && !annexes.empty()) {
        updated = updateGate(time) || updated;
    }

    if (m_currentProduct) {
        m_productionProgress += deltaTime * 0.0015;
        if (m_productionProgress >= productionTime()) {
            if (m_currentProduct->type == Product::Unit) {
                finalizeUnit();
            } else {
                finalizeResearch();
            }

            m_currentProduct.reset();
            m_productionProgress = 0;
        }

        updated = true;
    } else if (!m_productionQueue.empty()) {
        attemptStartProduction();
        updated = true;
    }

    return updated;
}

void Building::setPosition(const MapPos &pos, const bool initial)
{
    std::shared_ptr<Map> map = m_map.lock();
    REQUIRE(map, return);

    Unit::setPosition(map->snapPositionToGrid(pos, Size(data()->Size)), initial);
}

bool Building::canPlace(const MapPos &position, const MapPtr &map, const genie::Unit *data)
{
    REQUIRE(map, return false);
    REQUIRE(data, return false);

    std::vector<float> passable = DataManager::Inst().getTerrainRestriction(data->TerrainRestriction).PassableBuildableDmgMultiplier;

    const int tileX = position.x / Constants::TILE_SIZE;
    const int tileY = position.y / Constants::TILE_SIZE;

    const int valid1 = data->PlacementTerrain.first;
    const int valid2 = data->PlacementTerrain.first;

    const int width = data->ClearanceSize.x + data->Size.x;
    const int height = data->ClearanceSize.x + data->Size.x;

    if (!map->isValidTile(tileX - width/2, tileY - width/2)) {
        return false;
    }

    if (!map->isValidTile(tileX + width/2, tileY + height/2)) {
        return false;
    }

    for (int dx = 0; dx < width; dx++) {
        for (int dy = 0; dy < width; dy++) {
            const int terrainId = map->getTileAt(tileX + dx - width/2, tileY + dy - height/2).terrainId;
            if (valid1 != -1 && terrainId != valid1) {
                return false;
            }
            if (valid2 != -1 && terrainId != valid2) {
                return false;
            }
            if (!passable[terrainId]) {
                return false;
            }
        }
    }

    // Nothing that stays put (buildings, trees, gold, ...) may be in the way.
    // Entities are only registered on the tile of their center, so look a bit
    // further out to catch big ones.
    const float halfW = data->Size.x * Constants::TILE_SIZE;
    const float halfH = data->Size.y * Constants::TILE_SIZE;
    const int searchMargin = 3;
    const int firstCol = std::max(int((position.x - halfW) / Constants::TILE_SIZE) - searchMargin, 0);
    const int lastCol = std::min(int((position.x + halfW) / Constants::TILE_SIZE) + searchMargin, map->columnCount() - 1);
    const int firstRow = std::max(int((position.y - halfH) / Constants::TILE_SIZE) - searchMargin, 0);
    const int lastRow = std::min(int((position.y + halfH) / Constants::TILE_SIZE) + searchMargin, map->rowCount() - 1);

    for (int col = firstCol; col <= lastCol; col++) {
        for (int row = firstRow; row <= lastRow; row++) {
            for (const std::weak_ptr<Entity> &entity : map->entitiesAt(col, row)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || !other->data()) {
                    continue;
                }
                const genie::Unit &otherData = *other->data();

                // Units that walk get out of the way
                if (otherData.Type < genie::Unit::BuildingType && otherData.Speed > 0.f) {
                    continue;
                }

                const float otherHalfW = otherData.Size.x * Constants::TILE_SIZE;
                const float otherHalfH = otherData.Size.y * Constants::TILE_SIZE;
                const MapPos &otherPos = other->position();

                const float epsilon = 1.f; // touching is fine
                if (std::abs(otherPos.x - position.x) < halfW + otherHalfW - epsilon &&
                    std::abs(otherPos.y - position.y) < halfH + otherHalfH - epsilon) {
                    return false;
                }
            }
        }
    }

    return true;
}

// Can a unit of this kind stand at the center of this tile?
static bool tileFreeForUnit(const MapPtr &map, const int col, const int row, const genie::Unit &unitData)
{
    if (!map->isValidTile(col, row)) {
        return false;
    }

    const std::vector<float> &passable = DataManager::Inst().getTerrainRestriction(unitData.TerrainRestriction).PassableBuildableDmgMultiplier;
    const int terrainId = map->getTileAt(col, row).terrainId;
    if (terrainId < 0 || terrainId >= int(passable.size()) || passable[terrainId] <= 0.f) {
        return false;
    }

    const float x = (col + 0.5f) * Constants::TILE_SIZE;
    const float y = (row + 0.5f) * Constants::TILE_SIZE;
    const int margin = 3; // big buildings are only registered on their center tile

    for (int c = col - margin; c <= col + margin; c++) {
        for (int r = row - margin; r <= row + margin; r++) {
            if (!map->isValidTile(c, r)) {
                continue;
            }
            for (const std::weak_ptr<Entity> &entity : map->entitiesAt(c, r)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || !other->data()) {
                    continue;
                }
                const genie::Unit &otherData = *other->data();
                // Walking units move out of the way, flat things (farms) can be walked on
                if (otherData.Type < genie::Unit::BuildingType && otherData.Speed > 0.f) {
                    continue;
                }
                if (otherData.Class == genie::Unit::Farm) {
                    continue;
                }
                const bool solid = otherData.ObstructionType == genie::Unit::BuildingObstruction ||
                        otherData.ObstructionType == genie::Unit::MountainObstruction || !other->annexes.empty();
                if (!solid) {
                    continue;
                }

                const MapPos &otherPos = other->position();
                if (std::abs(otherPos.x - x) < otherData.Size.x * Constants::TILE_SIZE + unitData.Size.x * Constants::TILE_SIZE &&
                    std::abs(otherPos.y - y) < otherData.Size.y * Constants::TILE_SIZE + unitData.Size.y * Constants::TILE_SIZE) {
                    return false;
                }
            }
        }
    }

    return true;
}

MapPos Building::findSpawnPosition(const genie::Unit &unitData) const noexcept
{
    const MapPos fallback(position().x + data()->Size.x * Constants::TILE_SIZE + Constants::TILE_SIZE / 2,
                          position().y + Constants::TILE_SIZE / 2);

    const MapPtr map = m_map.lock();
    if (!map) {
        return fallback;
    }

    // The tiles the building covers
    const int firstCol = int(std::floor(position().x / Constants::TILE_SIZE - data()->Size.x + 0.01f));
    const int lastCol = int(std::ceil(position().x / Constants::TILE_SIZE + data()->Size.x - 0.01f)) - 1;
    const int firstRow = int(std::floor(position().y / Constants::TILE_SIZE - data()->Size.y + 0.01f));
    const int lastRow = int(std::ceil(position().y / Constants::TILE_SIZE + data()->Size.y - 0.01f)) - 1;

    // Prefer the side facing the camera (bottom of the screen: +x, -y)
    const MapPos front(position().x + data()->Size.x * Constants::TILE_SIZE, position().y - data()->Size.y * Constants::TILE_SIZE);

    for (int ring = 1; ring <= 8; ring++) {
        bool found = false;
        float bestDistance = std::numeric_limits<float>::max();
        MapPos best;
        for (int col = firstCol - ring; col <= lastCol + ring; col++) {
            for (int row = firstRow - ring; row <= lastRow + ring; row++) {
                // Only the outline of this ring
                if (col != firstCol - ring && col != lastCol + ring && row != firstRow - ring && row != lastRow + ring) {
                    continue;
                }
                if (!tileFreeForUnit(map, col, row, unitData)) {
                    continue;
                }
                const MapPos candidate((col + 0.5f) * Constants::TILE_SIZE, (row + 0.5f) * Constants::TILE_SIZE);
                const float distance = candidate.distance(front);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = candidate;
                    found = true;
                }
            }
        }
        if (found) {
            best.z = map->elevationAt(best);
            return best;
        }
    }

    return fallback;
}

void Building::finalizeUnit() noexcept
{
    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "owner went away";
        return;
    }

    const MapPos spawnPosition = findSpawnPosition(*m_currentProduct->unit);

    Unit::Ptr unit = UnitFactory::Inst().createUnit(m_currentProduct->unit->ID, owner, m_unitManager);
    if (!unit) {
        WARN << "Failed to finalize unit";
        return;
    }
    m_unitManager.add(unit, spawnPosition);

    if (m_hasGatherPoint && unit->data()->Speed > 0.f) {
        m_unitManager.moveUnitTo(unit, m_gatherPoint);
    }

    Player::Ptr player = unit->player().lock();
    if (player) {
        AudioPlayer::instance().playSound(unit->data()->TrainSound, player->civilization.id());
    } else {
        WARN << "Lost our player";
    }

    DBG << "Finalized" << unit->debugName;
}

bool Building::isResearchQueued(const genie::Tech *tech) const noexcept
{
    if (m_currentProduct && m_currentProduct->type == Product::Research && m_currentProduct->tech == tech) {
        return true;
    }
    for (const std::unique_ptr<Product> &product : m_productionQueue) {
        if (product->type == Product::Research && product->tech == tech) {
            return true;
        }
    }
    return false;
}

void Building::finalizeResearch() noexcept
{
    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "building owner went away";
        return;
    }
    owner->applyResearch(owner->civilization.techId(m_currentProduct->tech));

}

void Building::attemptStartProduction() noexcept
{
    if (m_productionQueue.empty()) {
        DBG << "empty queue";
        return;
    }

    Player::Ptr owner = player().lock();
    if (!owner) {
        WARN << "building owner went away";
        return;
    }

    const Product &product = *m_productionQueue.front();

    if (product.type == Product::Unit) {
        for (const genie::Resource<short, short> &cost : product.unit->Creatable.ResourceCosts) {
            if (cost.Paid) {
                continue;
            }

            const genie::ResourceType type = genie::ResourceType(cost.Type);
            if (owner->resourcesAvailable(type) < cost.Amount) {
                return;
            }
        }
    } else {
        for (const genie::Resource<int16_t, int8_t> &cost : product.tech->ResourceCosts) {
            if (cost.Paid) {
                continue;
            }

            const genie::ResourceType type = genie::ResourceType(cost.Type);
            if (owner->resourcesAvailable(type) < cost.Amount) {
                return;
            }
        }
    }

    m_productionProgress = 0.f;
    m_currentProduct = std::move(m_productionQueue.front());
    m_productionQueue.erase(m_productionQueue.begin());
}
