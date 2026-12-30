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

#include "Unit.h"

#include <genie/dat/Unit.h>
#include <genie/dat/ResourceUsage.h>
#include <genie/dat/UnitCommand.h>
#include <genie/dat/unit/Action.h>
#include <genie/dat/unit/AttackOrArmor.h>
#include <genie/dat/unit/Building.h>
#include <genie/dat/unit/Combat.h>
#include <genie/dat/unit/Creatable.h>
#include <genie/dat/unit/DamageGraphic.h>
#include <genie/dat/unit/Moving.h>
#include <genie/dat/UnitCommand.h>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <map>
#include <string>
#include <utility>

#include "Civilization.h"
#include "Map.h"
#include "UnitManager.h"
#include "audio/AudioPlayer.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "core/Utility.h"
#include "global/EventManager.h"
#include "mechanics/Player.h"
#include "resource/AssetManager.h"
#include "resource/DataManager.h"
#include "resource/LanguageManager.h"
#include "resource/Sprite.h"
#include "render/GraphicRender.h"

template<> struct std::hash<std::pair<int, int>> {
    std::size_t operator()(const std::pair<int, int> &point) const noexcept { return point.first ^ point.second; }
};


std::shared_ptr<Unit> Unit::fromEntity(const EntityPtr &entity) noexcept
{
    if (!entity) {
        return nullptr;
    }
    if (!entity->isUnit()) {
        return nullptr;
    }
    return std::static_pointer_cast<Unit>(entity);
}

Unit::Unit(const genie::Unit &data_, const std::shared_ptr<Player> &player_, UnitManager &unitManager) :
    Entity(Type::Unit, LanguageManager::getString(data_.LanguageDLLName) + " (" + std::to_string(data_.ID) + ")"),
    actions(this),
    m_playerId(player_->playerId),
    m_player(player_),
    m_unitManager(unitManager)
{
    m_renderer->setPlayerColor(player_->playerColor);
    m_renderer->setCivId(player_->civilization.id());

    setUnitData(data_);
    m_creationProgress = m_data->Creatable.TrainTime;

    player_->addUnit(this);
}

Unit::Unit(const genie::Unit &data_, const std::shared_ptr<Player> &player_, UnitManager &unitManager, const Entity::Type type) :
    Entity(type, LanguageManager::getString(data_.LanguageDLLName) + " (" + std::to_string(data_.ID) + ")"),
    actions(this),
    m_playerId(player_->playerId),
    m_player(player_),
    m_unitManager(unitManager)
{
    m_renderer->setPlayerColor(player_->playerColor);

    setUnitData(data_);
    m_creationProgress = m_data->Creatable.TrainTime;

    player_->addUnit(this);
}

Unit::~Unit()
{
    Player::Ptr owner = m_player.lock();
    if (owner) {
        // TODO: don't do that here
        forEachVisibleTile([&](const int tileX, const int tileY) {
            owner->visibility->removeUnitLookingAt(tileX, tileY);
        });

        owner->removeUnit(this);
    }
}

void Unit::setAngle(const float angle) noexcept
{
    m_angle = angle;
    m_renderer->setAngle(angle);
}

bool Unit::update(Time time) noexcept
{
    if (isDying()) {
        return Entity::update(time);
    }

    if (isDead()) {
        return false;
    }

    bool updated = false;

    m_prevTime = time;

    for (Annex &annex : annexes) {
        updated = annex.unit->update(time) || updated;
    }

    if (actions.m_currentAction) {
        ActionPtr currentAction = actions.m_currentAction;

        IAction::UnitState prevState = currentAction->unitState();

        switch(currentAction->update(time)) {
        case IAction::UpdateResult::Completed:
            DBG << "Action completed" << currentAction->type;
            actions.removeAction(currentAction);
            break;
        case IAction::UpdateResult::Updated:
            updated = true;
            break;
        case IAction::UpdateResult::NotUpdated:
            break;
        case IAction::UpdateResult::Failed:
            WARN << currentAction->type << "action failed";
            actions.m_actionQueue.clear();
            actions.removeAction(currentAction);
            break;
        }

        if (!actions.m_currentAction || currentAction != actions.m_currentAction || prevState != actions.m_currentAction->unitState()) {
            updateGraphic();
        }
    }


    return Entity::update(time) || updated;
}

void Unit::setPlayer(const std::shared_ptr<Player> &newPlayer)
{
    REQUIRE(newPlayer, return);

    // TODO: the unit will still receive upgrades from the old player,
    // because we apply research and updates to the unit data, and don't use it as modifiers.

    Player::Ptr oldPlayer = m_player.lock();
    if (newPlayer == oldPlayer) {
        return;
    }

    if (oldPlayer && m_lineOfSight) {
        forEachVisibleTile([&](const int tileX, const int tileY) {
            oldPlayer->visibility->removeUnitLookingAt(tileX, tileY);
        });
    }

    m_player = newPlayer;
    m_playerId = newPlayer->playerId;
    m_renderer->setPlayerColor(newPlayer->playerColor);
    actions.clearActionQueue();

    m_lineOfSight = data()->LineOfSight;

    // TODO merf, don't really want this to happen here, maybe use events?
    forEachVisibleTile([&](const int tileX, const int tileY) {
        newPlayer->visibility->addUnitLookingAt(tileX, tileY);
    });

    for (const Annex &annex : annexes) {
        annex.unit->setPlayer(newPlayer);
    }

    // Gates let their owner through, and the grid keeps who that is
    if (const MapPtr map = this->map()) {
        map->refreshObstacle(*this);
    }
}

ScreenRect Unit::screenRect() const noexcept
{
    ScreenRect ret = m_renderer->rect();

    for (const Annex &annex : annexes) {
        ScreenRect annexRect = annex.unit->screenRect();
        if (annexRect.isEmpty()) {
            continue;
        }
        annexRect = annexRect + annex.offset.toScreen();
        if (ret.isEmpty()) {
            ret = annexRect;
        } else {
            ret += annexRect;
        }
    }

    return ret;
}

bool Unit::containsCursorPos(const ScreenPos &pos) const noexcept
{
    if (m_renderer->containsCursorPos(pos)) {
        return true;
    }

    for (const Annex &annex : annexes) {
        if (annex.unit->containsCursorPos(pos + annex.offset.toScreen())) {
            return true;
        }
    }
    return false;
}

Unit::CursorHit Unit::cursorHit(const ScreenPos &pos) const noexcept
{
    if (!isAlive()) {
        return CursorHit::None;
    }
    if (containsCursorPos(pos)) {
        return CursorHit::OnPixels;
    }
    if (m_data->Speed <= 0.f) {
        return CursorHit::None; // buildings, trees, mines: big enough
    }
    // Where the current frame is drawn, and a little around it
    const float margin = 3.f;
    ScreenRect rect = m_renderer->rect();
    if (rect.isEmpty()) {
        return CursorHit::None;
    }
    rect.x -= margin;
    rect.y -= margin;
    rect.width += 2.f * margin;
    rect.height += 2.f * margin;
    return rect.contains(pos) ? CursorHit::Near : CursorHit::None;
}

void Unit::setCreationProgress(float progress) noexcept
{
    if (m_data->Type == genie::Unit::BuildingType) {
        if (m_creationProgress < m_data->Creatable.TrainTime && progress >= m_data->Creatable.TrainTime) {
            m_renderer->setSprite(defaultGraphics);
        } else if (m_creationProgress == m_data->Creatable.TrainTime && progress < m_data->Creatable.TrainTime) {
            m_renderer->setSprite(m_data->Building.ConstructionGraphicID);
        }
    }

    m_creationProgress = std::min(progress, float(m_data->Creatable.TrainTime));

    if (m_data->Type == genie::Unit::BuildingType && progress < m_data->Creatable.TrainTime) {
        m_renderer->setAngle(M_PI_2 + 2. * M_PI * (creationProgress()));
    } else {
        m_renderer->setAngle(m_angle); // blarf
    }
}

void Unit::increaseCreationProgress(float progress) noexcept
{
    setCreationProgress(m_creationProgress + progress);
}

float Unit::creationProgress() const noexcept
{
    if (IS_UNLIKELY(m_data->Creatable.TrainTime == 0)) {
        return 1;
    }

    return m_creationProgress / float(m_data->Creatable.TrainTime);
}

void Unit::receiveAttack(const genie::unit::AttackOrArmor &attack, const float damageMultiplier) noexcept
{
    if (hitpointsLeft() <= 0) {
        return;
    }

    float newDamage = 0;
    for (const genie::unit::AttackOrArmor &armor : m_data->Combat.Armours) {
        if (attack.Class != armor.Class) {
            continue;
        }

        newDamage += std::max(attack.Amount - armor.Amount, 0);
    }
    newDamage *= damageMultiplier;
    newDamage = std::max(newDamage, 1.f);
    m_damageTaken += newDamage;
    onDamageTaken();
}

void Unit::takeDamage(const float amount)
{
    if (hitpointsLeft() <= 0) {
        return;
    }

    m_damageTaken = std::max(m_damageTaken + amount, 0.f);
    onDamageTaken();
}

void Unit::onDamageTaken()
{
    if (hitpointsLeft() <= 0) {
        kill();
    } else {
        const int damagedPercent = 100 * m_damageTaken / data()->HitPoints;
        const genie::unit::DamageGraphic *graphic = nullptr;
        for (const genie::unit::DamageGraphic &damageGraphic : data()->DamageGraphics) {
            if (damagedPercent < damageGraphic.DamagePercent) {
                continue;
            }
            if (!graphic || damageGraphic.DamagePercent > graphic->DamagePercent) {
                graphic = &damageGraphic;
            }
        }
        if (graphic) {
            switch (graphic->ApplyMode) {
            case genie::unit::DamageGraphic::OverlayGraphic:
                m_renderer->setDamageOverlay(graphic->GraphicID);
                break;
            case genie::unit::DamageGraphic::OverlayRandomly:
                WARN << "Random overlay damage graphics not implemented yet";
                m_renderer->setDamageOverlay(graphic->GraphicID);
                break;
            case genie::unit::DamageGraphic::ReplaceGraphic:
                m_renderer->setSprite(graphic->GraphicID);
                break;
            }
        }
    }

}

void Unit::kill() noexcept
{
    m_damageTaken = data()->HitPoints;

    // Takes no room any more, and neither do the parts (e. g. the door of a
    // gate), which are on the map too but not drawn
    const MapPtr map = this->map();
    if (map) {
        map->removeObstacle(id);
    }
    for (Annex &annex : annexes) {
        if (!annex.unit) {
            continue;
        }
        annex.unit->m_damageTaken = annex.unit->data()->HitPoints;
        if (map) {
            map->removeObstacle(annex.unit->id);
        }
    }

    m_renderer->setPlaySounds(true);
    m_renderer->setSprite(m_data->DyingGraphic);

    if (data()->DyingSound != -1) {
        Player::Ptr owner = m_player.lock();
        if (owner) {
            AudioPlayer::instance().playSound(data()->DyingSound, owner->civilization.id());
        }
    }
}

bool Unit::isDying() const noexcept
{
    if (m_damageTaken < m_data->HitPoints) {
        return false;
    }

    // Check if the death animation has finished
    if (m_renderer->currentFrame() >= m_renderer->frameCount() - 1) {
        return false;
    }

    // If it is a gatherable resource, check if there is any left
    if (m_data->CanBeGathered || isHuntable()) {
        for (const ResourceEntry resource : resources) {
            if (resource.second > 0) {
                return false;
            }
        }
    }

    // Otherwise we are dying indeed;
    return true;
}

bool Unit::isHuntable() const noexcept
{
    return m_data && (m_data->Class == genie::Unit::PreyAnimal || m_data->Class == genie::Unit::PredatorAnimal ||
                      m_data->Class == genie::Unit::Livestock);
}

bool Unit::isDead() const noexcept
{
    if (m_damageTaken < m_data->HitPoints) {
        return false;
    }

    // Check if the death animation has finished
    if (m_renderer->currentFrame() < m_renderer->frameCount() - 1) {
        return false;
    }

    if (m_data->CanBeGathered || isHuntable()) {
        for (const ResourceEntry &resource : resources) {
            if (resource.second > 0) {
                return false;
            }
        }
    }

    return true;
}

Size Unit::selectionSize() const noexcept
{
    return Size(data()->OutlineSize.x * Constants::TILE_SIZE, data()->OutlineSize.y * Constants::TILE_SIZE);
}

void Unit::setMap(const MapPtr &newMap) noexcept
{
    for (Annex &annex : annexes) {
        annex.unit->setMap(newMap);
    }

    Entity::setMap(newMap);
}

void Unit::setPosition(const MapPos &pos, const bool initial)
{
    if (pos == position()) {
        return;
    }

    Player::Ptr owner = player().lock();


    MapPos oldTilePosition = position() / Constants::TILE_SIZE;
    MapPos newTilePosition = pos / Constants::TILE_SIZE;
    oldTilePosition.floor();
    newTilePosition.floor();
    const bool switchedTile = oldTilePosition != newTilePosition;
    if (switchedTile) {
        EventManager::unitMoved(this, oldTilePosition, newTilePosition);
    }

    if (!m_lineOfSight) {
        m_lineOfSight = data()->LineOfSight;
    }

    // TODO merf, don't really want this to happen here, maybe use events?
    std::unordered_set<std::pair<int, int>> tilesHidden;
    if (switchedTile && !initial && owner) {
        forEachVisibleTile([&](const int tileX, const int tileY) {
            tilesHidden.insert({tileX, tileY});
        });
    }

    Entity::setPosition(pos, initial);

    for (Annex &annex : annexes) {
        annex.unit->setPosition(pos + annex.offset, initial);
    }

    if (data()->Type >= genie::Unit::CombatantType) {
        m_unitManager.onCombatantUnitsMoved();
    }

    if (!owner) {
        WARN << "No player set!";
        return;
    }

    std::unordered_set<std::pair<int, int>> newVisibleTiles;
    if (switchedTile) {
        // Now we can update it with the current data, we have collected what we saw last time
        m_lineOfSight = data()->LineOfSight;
        forEachVisibleTile([&](const int tileX, const int tileY) {
            const std::pair<int, int> tile(tileX, tileY);
            if (tilesHidden.count(tile)) {
                tilesHidden.erase(tile);
            } else {
                newVisibleTiles.insert(tile);
            }
        });

        for (const std::pair<int, int> &tile : tilesHidden) {
            owner->visibility->removeUnitLookingAt(tile.first, tile.second);
        }
        for (const std::pair<int, int> &tile : newVisibleTiles) {
            owner->visibility->addUnitLookingAt(tile.first, tile.second);
        }
    }
}

int Unit::foundationTerrain() const
{
    return data()->Building.FoundationTerrainID;
}

void Unit::setUnitData(const genie::Unit &data_) noexcept
{
    m_data = &data_;

    defaultGraphics = AssetManager::Inst()->getGraphic(m_data->StandingGraphic.first);
    if (m_data->Moving.WalkingGraphic >= 0) {
        m_movingGraphics = AssetManager::Inst()->getGraphic(m_data->Moving.WalkingGraphic);
    }

    if (!defaultGraphics) {
        WARN << "Failed to load default graphics";
    }

    m_renderer->setSprite(defaultGraphics);

    actions.m_autoTargetTasks.tasks.clear();
    for (const Task &task : actions.availableActions()) {
        if (!task.data->EnableTargeting) {
            continue;
        }
        actions.m_autoTargetTasks.add(task);
    }

    // A new size or obstruction (an upgrade, a gate door opening) changes what it blocks
    if (const MapPtr map = this->map()) {
        map->refreshObstacle(*this);
    }
}

bool Unit::canMatchGenieUnitID(const int otherID) const
{
    const int myID = m_data->ID;
    if (otherID == myID) {
        return true;
    }

    Player::Ptr owner = m_player.lock();
    REQUIRE(owner, return false);

    for (const genie::Unit *swappable : owner->civilization.swappableUnits(m_data->Action.TaskSwapGroup)) {
        if (swappable->ID == otherID) {
            return true;
        }
    }

    return false;
}

Size Unit::clearanceSize() const noexcept
{
    return Size(data()->Size.x * Constants::TILE_SIZE, data()->Size.y * Constants::TILE_SIZE);
}

MapRect Unit::mapRect() const noexcept
{
    // I don't take into account height (as in Z), idk lol
    MapRect ret(position() / Constants::TILE_SIZE, tileSize());

    for (const Annex &annex : annexes) {
        MapRect annexRect = annex.unit->mapRect();
        if (annexRect.isEmpty()) {
            continue;
        }
        annexRect = annexRect + annex.offset;
        if (ret.isEmpty()) {
            ret = annex.unit->mapRect();
        } else {
            ret += annex.unit->mapRect();
        }
    }

    return ret;
}

Size Unit::tileSize() const noexcept
{
    return Size(data()->Size);
}

double Unit::distanceTo(const Unit::Ptr &otherUnit) const noexcept
{
    const double centreDistance = position().distance(otherUnit->position());
    const Size otherSize = otherUnit->clearanceSize();
    const Size size = clearanceSize();
    const double clearance = std::max(size.width, size.height) + std::max(otherSize.width, otherSize.height);
    return centreDistance - clearance;
}

float Unit::tallness() const noexcept
{
    return data()->Size.z * Constants::TILE_SIZE;
}

void Unit::forEachVisibleTile(const std::function<void (const int, const int)> &action)
{
    const int los = m_lineOfSight;
    const int tileXOffset = position().x / Constants::TILE_SIZE;
    const int tileYOffset = position().y / Constants::TILE_SIZE;
    for (int y=-los; y<= los; y++) {
        for (int x=-los; x<= los; x++) {
            if (x*x + y*y < los*los) {
                action(x + tileXOffset, y + tileYOffset);
            }
        }
    }
}

bool Unit::wasKilled() const noexcept
{
    return m_data && m_data->HitPoints > 0 && m_damageTaken >= m_data->HitPoints;
}

float Unit::hitpointsLeft() const noexcept
{
    return std::max((data()->HitPoints * creationProgress() - m_damageTaken), 0.f);
}

float Unit::healthLeft() const noexcept
{
    const float healthpoints = hitpointsLeft();
    if (healthpoints <= 0) {
        return 0.f;
    }

    return healthpoints / data()->HitPoints;
}

void Unit::updateGraphic()
{
    // A foundation that was just placed has no hitpoints yet (they grow with the
    // construction), but it is not destroyed
    const bool underConstruction = m_data->Type == genie::Unit::BuildingType && creationProgress() < 1.f;
    const bool destroyed = hitpointsLeft() <= 0 && (!underConstruction || m_damageTaken > 0);

    if (destroyed && !isDying()) {
        m_renderer->setSprite(m_data->DyingGraphic);
        return;
    }

    if (underConstruction && !destroyed) {
        m_renderer->setSprite(m_data->Building.ConstructionGraphicID);
        return;
    }

    // On network clients the state comes from the server instead of a local action
    const bool hasAction = m_hasRemoteState ? m_remoteType != IAction::Type::None : bool(actions.m_currentAction);
    const IAction::Type actionType = m_hasRemoteState ? m_remoteType : (actions.m_currentAction ? actions.m_currentAction->type : IAction::Type::None);
    const IAction::UnitState unitState = m_hasRemoteState ? m_remoteUnitState : (actions.m_currentAction ? actions.m_currentAction->unitState() : IAction::Idle);

    if ((hasAction && unitState != IAction::Idle) || isDying()) {
        m_renderer->setPlaySounds(true);
    } else {
        m_renderer->setPlaySounds(false);
    }

    if (!hasAction) {
        m_renderer->setSprite(defaultGraphics);
        return;
    }

    const genie::ActionType taskType = m_hasRemoteState ? m_remoteTaskType : actions.m_currentAction->taskType();

    SpritePtr graphic;

    switch (actionType) {
    case IAction::Type::Move:
        for (const genie::Task &task : DataManager::Inst().getTasks(m_data->ID)) {
            if (task.ActionType != genie::ActionType::GatherRebuild && task.ActionType != genie::ActionType::Hunt) {
                continue;
            }

            if (task.ResourceIn == -1) {
                continue;
            }

            if (resources[genie::ResourceType(task.ResourceIn)] <= 0) {
                continue;
            }

            if (task.CarryingGraphicID == -1) {
                continue;
            }

            graphic = AssetManager::Inst()->getGraphic(task.CarryingGraphicID);
            break;
        }

        if (!graphic) {
            graphic = m_movingGraphics;
        }

        break;
    case IAction::Type::Attack: {
        if (unitState != IAction::UnitState::Attacking) {
            graphic = defaultGraphics;
            break;
        }

        const int attackSpriteID = data()->Combat.AttackGraphic;
        if (attackSpriteID == -1) {
            graphic = defaultGraphics;
            break;
        }

        if (m_renderer->spriteId() == attackSpriteID && m_renderer->isRunning()) {
            return;
        }

        graphic = AssetManager::Inst()->getGraphic(data()->Combat.AttackGraphic);
        if (graphic) {
            m_renderer->setCurrentFrame(0);
            graphic->setRunOnce(true);
        }
        break;
    }
    default:
        graphic = AssetManager::Inst()->getGraphic(actions.taskGraphicId(taskType, unitState));
        break;
    }

    if (!graphic || !graphic->isValid()) {
        DBG << "No graphic" << actionType << debugName;
        graphic = defaultGraphics;
    }

    m_renderer->setSprite(graphic);
}

void Unit::setRemoteState(const IAction::Type type, const genie::ActionType taskType, const IAction::UnitState state)
{
    if (m_hasRemoteState && type == m_remoteType && taskType == m_remoteTaskType && state == m_remoteUnitState) {
        return;
    }
    m_hasRemoteState = true;
    m_remoteType = type;
    m_remoteTaskType = taskType;
    m_remoteUnitState = state;
    updateGraphic();
}

void Unit::setRemoteHitpoints(const float hitpoints, const bool dying)
{
    // Only the server says when a unit dies: no hitpoints alone can also be a
    // foundation that was just placed
    if (dying) {
        if (!isDying() && !isDead()) {
            kill();
        }
        return;
    }

    const float damage = std::max(m_data->HitPoints * creationProgress() - hitpoints, 0.f);
    if (damage == m_damageTaken) {
        return;
    }
    m_damageTaken = damage;
    if (hitpointsLeft() > 0) {
        onDamageTaken(); // the damage graphics (burning buildings...)
    }
}

DopplegangerEntity::Ptr DopplegangerEntity::fromEntity(const std::shared_ptr<Entity> &entity)
{
    if (!entity) {
        return nullptr;
    }
    if (!entity->isDoppleganger()) {
        return nullptr;
    }
    return std::static_pointer_cast<DopplegangerEntity>(entity);
}

DopplegangerEntity::DopplegangerEntity(const Unit::Ptr &originalUnit) :
    StaticEntity(Type::Doppleganger, "Doppleganger for " + originalUnit->debugName, Size(originalUnit->data()->Size)),
    ownerID(originalUnit->playerId()),
    originalUnitData(originalUnit->data()),
    m_unitManager(originalUnit->unitManager()),
    m_originalUnit(originalUnit)
{
    const genie::Unit *data = originalUnit->data();
    if (data->CreateDoppelgangerOnDeath == genie::Unit::DoppelgangerWhenDying) {
        m_dyingGraphic = data->DyingGraphic;
    }
    m_deadGraphic = originalUnit->data()->Building.DestructionRubbleGraphicID;

    m_renderer = originalUnit->renderer().copy();
}

bool DopplegangerEntity::update(Time /*time*/) noexcept
{
    if (m_isRubble || !isVisible) {
        return false;
    }

    Unit::Ptr originalUnit = m_originalUnit.lock();
    if (!originalUnit || (originalUnit->isDead())) {
        if (m_deadGraphic != -1) {
            m_renderer->setSprite(m_deadGraphic);
            m_isRubble = true;
        }
        return true;
    }

    return false;
}

bool DopplegangerEntity::shouldBeRemoved() const noexcept
{
    // We are rubble, we stay forever
    if (m_isRubble) {
        return false;
    }

    Unit::Ptr originalUnit = m_originalUnit.lock();
    if (!originalUnit) {
        // shouldn't really happen
        if (m_deadGraphic == -1) {
            return true;
        }
        return false;
    }

    if (originalUnit->isVisible && !originalUnit->isDead()) {
        return true;
    }

    return false;
}

