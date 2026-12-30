#include "Missile.h"

#include <genie/Types.h>
#include <genie/dat/Unit.h>
#include <genie/dat/unit/Combat.h>
#include <genie/dat/unit/Missile.h>
#include <genie/dat/unit/Moving.h>
#include <math.h>
#include <stdlib.h>
#include <algorithm>
#include <limits>
#include <string>
#include <utility>

#include "audio/AudioPlayer.h"
#include "resource/LanguageManager.h"
#include "resource/AssetManager.h"
#include "mechanics/UnitManager.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/UnitManager.h"
#include "resource/AssetManager.h"
#include "resource/Sprite.h"
#include "resource/LanguageManager.h"
#include "render/GraphicRender.h"

Missile::Missile(const genie::Unit &data, const Unit::Ptr &sourceUnit, const MapPos &target, const Unit::Ptr &targetUnit) :
    Entity(Type::Missile, LanguageManager::getString(data.LanguageDLLName) + " (" + std::to_string(data.ID) + ")"),
    playerId(sourceUnit->playerId()),
    m_sourceUnit(sourceUnit),
    m_targetUnit(targetUnit),
    m_player(sourceUnit->player()),
    m_unitManager(sourceUnit->unitManager()),
    m_data(data),
    m_targetPosition(target)
{
    m_attacks = sourceUnit->data()->Combat.Attacks;
    sourceUnit->activeMissiles++;
    defaultGraphics = AssetManager::Inst()->getGraphic(data.StandingGraphic.first);
    m_renderer->setSprite(defaultGraphics);

    // The blast is set on the unit that fires (a mangonel has a radius of
    // 1), its projectile only has a level and no radius
    const genie::Unit &sourceData = *sourceUnit->data();
    if (sourceData.Combat.BlastWidth > 0.f) {
        setBlastType(Missile::BlastType(sourceData.Combat.BlastAttackLevel), sourceData.Combat.BlastWidth);
    } else {
        setBlastType(Missile::BlastType(data.Combat.BlastAttackLevel), data.Combat.BlastWidth);
    }

    DBG << "Firing at" << target;
    DBG << "Target unit at" << targetUnit->position();
}

Missile::~Missile()
{
    Unit::Ptr sourceUnit = m_sourceUnit.lock();
    if (sourceUnit) {
        sourceUnit->activeMissiles--;
    }
}

std::shared_ptr<Missile> Missile::fromEntity(const EntityPtr &entity) noexcept
{
    if (!entity) {
        return nullptr;
    }
    if (!entity->isMissile()) {
        return nullptr;
    }
    return std::static_pointer_cast<Missile>(entity);
}

void Missile::setBlastType(const BlastType type, const float radius) noexcept
{
    m_blastType = type;

    switch(type) {
    case DamageTargetOnly:
        break;
    case DamageResources:
    case DamageTrees:
    case DamageNearby:
        m_blastRadius = radius;
        break;
    default:
        WARN << "unknown blast type" << type << radius;
        m_blastType = DamageTargetOnly;
        break;
    }
}

bool Missile::initialize()
{
    m_startingElevation = position().z;

    // Horizontal distance, the height is handled by the arc
    m_distanceLeft = std::hypot(m_targetPosition.x - position().x, m_targetPosition.y - position().y);
    const float heightDifference = (position().z - m_targetPosition.z);

    float arc = m_data.Missile.ProjectileArc;
    if (arc < 0) {
        arc = std::abs(arc);
    }
    m_zVelocity = m_data.Speed * arc;

    // Parabola that comes down exactly on the target: z(d) = z0 + v*d - a*d^2/2
    // reaches the target height at d = distance
    const float distance = std::max(m_distanceLeft, 1.f);
    m_zAcceleration = 2.f * (m_zVelocity * distance + heightDifference) / (distance * distance);

    m_angle = position().angleTo(m_targetPosition);
    m_renderer->setAngle(position().toScreen().angleTo(m_targetPosition.toScreen()));

    return false;
}


bool Missile::update(Time time) noexcept
{
    if (isExploding()) {
        m_renderer->setCurrentFrame(m_renderer->currentFrame() + 1);
        return true;
    }

    if (!m_isFlying) {
        return false;
    }

    MapPtr map = m_map.lock();
    if (!map) {
        WARN << "No map!";
        return false;
    }

    Player::Ptr player = m_player.lock();

    if (position().z <= map->elevationAt(position())) {
        DBG << "we hit the ground, we're at" << position().z << "ground at" << map->elevationAt(position());
        DBG << "Distance lefT:" << position().distance(m_targetPosition);
        if (m_blastType != DamageTargetOnly) {
            explode(map);
        }
        die();
        return false;
    }

    if (m_previousUpdateTime == 0) {
        m_previousUpdateTime = time;
        m_previousSmokeTime = time;
        return initialize();
    }

    const float elapsed = time - m_previousUpdateTime;
    m_previousUpdateTime = time;

    float movement = elapsed * m_data.Speed * Constants::SPEED_TO_MAP_UNITS_PER_MS;
    m_distanceLeft -= movement;

    MapPos newPos = position();
    newPos.x += movement * cos(m_angle);
    newPos.y += movement * sin(m_angle);

    m_zVelocity -= m_zAcceleration * movement;
    newPos.z += m_zVelocity * movement;

    int tileX = newPos.x / Constants::TILE_SIZE;
    int tileY = newPos.y / Constants::TILE_SIZE;

    if (!map->isValidTile(tileX, tileY)) {
        DBG << "out of bounds";
        m_isFlying = false;
        return false;
    }

    if (m_data.Moving.TrackingUnit != -1 && rand() % 100 < m_data.Moving.TrackingUnitDensity * 100 * 0.15) {
        m_previousSmokeTime = time;
        if (player) {
            const genie::Unit &trailingData = player->civilization.unitData(m_data.Moving.TrackingUnit);
            DecayingEntity::Ptr trailingUnit = std::make_shared<DecayingEntity>(
                        trailingData.StandingGraphic.first,
                        0.f,
                        Size(trailingData.Size)
                        );
            trailingUnit->setMap(m_map.lock());
            trailingUnit->setPosition(position());
            m_unitManager.addStaticEntity(trailingUnit);
        }

    }
    if (movement != 0.f && m_zVelocity != 0.f) {
        const int nextFrame = std::round((0.5 - m_zVelocity / movement) * m_renderer->frameCount());
        m_renderer->setCurrentFrame(std::clamp(nextFrame, 0, m_renderer->frameCount()));
    } else {
        m_renderer->setCurrentFrame(0);
    }

    std::vector<Unit::Ptr> hitUnits;

    Unit::Ptr targetUnit = m_targetUnit.lock();

    if (m_blastType == DamageTargetOnly) {
        if (!targetUnit) {
            WARN << "lost target";
            die();
            return true;
        }

        // We need to test the intermediate, because otherwise the previous position and the next position are too far away
        // Could use something more efficient (bresenham? some magic line intersection?), but not a hot path (for now)

        float minDistance = distanceTo(newPos, targetUnit);
        for (int i=1; i<= std::ceil(movement); i++) {
            MapPos testPos = position();
            testPos.x += i * cos(m_angle);
            testPos.y += i * sin(m_angle);
            testPos.z = newPos.z;

            const float distance = distanceTo(targetUnit);
            if (distance <= m_blastRadius)  {
                minDistance = distance;
                break;
            }
        }

        setPosition(newPos);
        if (minDistance > m_blastRadius)  {
            return true;
        }

        Unit::Ptr sourceUnit = m_sourceUnit.lock();

        DBG << debugName << "from" << m_sourceUnit.lock()->debugName << "hit our target" << targetUnit->debugName;
        DBG << minDistance << newPos.distance(targetUnit->position());
        DBG << targetUnit->position() << newPos;

        hitUnits.push_back(targetUnit);
    } else {
        // Area damage happens once, where it lands
        setPosition(newPos);
        if (m_distanceLeft <= 0.f) {
            explode(map);
            die();
        }
        return true;
    }

    if (hitUnits.empty()) {
        return true;
    }

    // make sure we don't live forever because of some bug
    if (m_distanceLeft <= 0) {
        die();
    }

    int playerId = player ? player->playerId : -1;
    for (Unit::Ptr &hitUnit : hitUnits) {
        if (m_blastType != DamageTrees && hitUnit->data()->Class == genie::Unit::Tree) {
            continue;
        }

        if (m_data.Missile.HitMode && hitUnit->playerId() == playerId) {
            continue;
        }

        float damageMultiplier = 1.f;
        if (hitUnit->position().z < m_startingElevation) {
            damageMultiplier = 3.f/2.f;
        }
        DBG << debugName << "hit a unit" << hitUnit->debugName << "damage multiplier" << damageMultiplier;
        for (const genie::unit::AttackOrArmor &attack : m_attacks) {
            hitUnit->receiveAttack(attack, damageMultiplier);
        }
    }


    // We hit a unit, and we're only supposed to hit our target, so disappear
    if (m_blastType == DamageTargetOnly) {
        die();
    }

    return true;
}

bool Missile::isExploding() const noexcept
{
    return !m_isFlying && m_renderer->currentFrame() < m_renderer->frameCount() - 1;
}

double Missile::distanceTo(const std::shared_ptr<Unit> &otherUnit) const noexcept
{
    const double centreDistance = position().distance(otherUnit->position());
    const Size otherSize = otherUnit->clearanceSize();
    const Size size = clearanceSize();
    const double clearance = std::max(size.width, size.height) + std::max(otherSize.width, otherSize.height);
    return centreDistance - clearance;
}

double Missile::distanceTo(const MapPos &sourcePosition, const std::shared_ptr<Unit> &otherUnit) const noexcept
{
    const double centreDistance = sourcePosition.distance(otherUnit->position());
    const Size otherSize = otherUnit->clearanceSize();
    const Size size = clearanceSize();
    const double clearance = std::max(size.width, size.height) + std::max(otherSize.width, otherSize.height);
    return centreDistance - clearance;
}

Size Missile::clearanceSize() const noexcept
{
    return Size(m_data.Size.x * Constants::TILE_SIZE, m_data.Size.y * Constants::TILE_SIZE);
}

Size Missile::tileSize() const
{
    return Size(m_data.Size);
}

void Missile::explode(const std::shared_ptr<Map> &map)
{
    if (m_exploded || !map) {
        return;
    }
    m_exploded = true;

    const MapPos impact = position();
    const float radius = std::max(m_blastRadius, 0.25f) * Constants::TILE_SIZE;
    const int tileX = impact.x / Constants::TILE_SIZE;
    const int tileY = impact.y / Constants::TILE_SIZE;
    // Entities are only registered on their center tile, so look further for big ones
    const int range = int(std::ceil(m_blastRadius)) + 3;

    const Unit::Ptr sourceUnit = m_sourceUnit.lock();
    const Player::Ptr player = m_player.lock();
    const int ownerId = player ? player->playerId : -1;

    std::vector<Unit::Ptr> hitUnits;
    for (int dx = tileX - range; dx <= tileX + range; dx++) {
        for (int dy = tileY - range; dy <= tileY + range; dy++) {
            if (!map->isValidTile(dx, dy)) {
                continue;
            }
            for (const std::weak_ptr<Entity> &entity : map->entitiesAt(dx, dy)) {
                Unit::Ptr otherUnit = Unit::fromEntity(entity);
                if (!otherUnit || otherUnit == sourceUnit || !otherUnit->isAlive()) {
                    continue;
                }
                if (otherUnit->data()->Class == genie::Unit::Tree && m_blastType > DamageTrees) {
                    continue;
                }
                if (m_data.Missile.HitMode && otherUnit->playerId() == ownerId) {
                    continue;
                }

                // Distance from the impact to the edge of the unit
                const float edgeX = std::max(0.f, std::abs(otherUnit->position().x - impact.x) - otherUnit->data()->Size.x * Constants::TILE_SIZE);
                const float edgeY = std::max(0.f, std::abs(otherUnit->position().y - impact.y) - otherUnit->data()->Size.y * Constants::TILE_SIZE);
                if (std::hypot(edgeX, edgeY) <= radius) {
                    hitUnits.push_back(otherUnit);
                }
            }
        }
    }

    for (const Unit::Ptr &hitUnit : hitUnits) {
        float damageMultiplier = 1.f;
        if (hitUnit->position().z < m_startingElevation) {
            damageMultiplier = 3.f/2.f;
        }
        DBG << debugName << "blast hit" << hitUnit->debugName;
        for (const genie::unit::AttackOrArmor &attack : m_attacks) {
            hitUnit->receiveAttack(attack, damageMultiplier);
        }
    }
}

void Missile::die()
{
    m_isFlying = false;
    m_renderer->setSprite(m_data.DyingGraphic);

    Player::Ptr player = m_player.lock();
    if (player && m_data.DyingSound != -1) {
        AudioPlayer::instance().playSound(m_data.DyingSound, player->civilization.id());
    }
}
