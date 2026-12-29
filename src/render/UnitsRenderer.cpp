#include "UnitsRenderer.h"

#include "Camera.h"

#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitManager.h"
#include "mechanics/Missile.h"
#include "mechanics/Map.h"
#include "GraphicRender.h"
#include "IRenderTarget.h"

#ifdef DEBUG_PATHFINDING
#include "actions/ActionMove.h"
#endif

#include <SFML/Graphics.hpp>
#include <genie/dat/Unit.h>

#include <algorithm>
#include <unordered_set>

namespace {

const Unit::Annex *gateDoorOf(const Unit &unit)
{
    if (unit.data()->Class != genie::Unit::Gate) {
        return nullptr;
    }
    for (const Unit::Annex &annex : unit.annexes) {
        const genie::Unit *data = annex.unit ? annex.unit->data() : nullptr;
        if (data && data->Class == genie::Unit::Gate && data->Building.TransformUnit >= 0) {
            return &annex;
        }
    }
    return nullptr;
}

/// A gate is one graphic, but four tiles long: a post, the door and a post.
/// Sorted by its center, what stands next to a post goes wrong, so each part
/// is sorted by where it stands; and what is in the doorway is in front of
/// the door. The door annex is drawn by the gate already.
} // namespace

std::vector<UnitsRenderer::DrawPiece> UnitsRenderer::drawPieces(const std::vector<Unit::Ptr> &units)
{
    struct Doorway {
        MapPos center;
        float halfX = 0.f, halfY = 0.f;
        float depth = 0.f;
        int along = -1; // 0 along x, 1 along y, -1 diagonal (flat on the screen or edge on)
        float halfLength = 0.f; // of the whole gate
    };
    std::vector<Doorway> doorways;
    std::unordered_set<const Unit *> doors;
    for (const Unit::Ptr &unit : units) {
        if (const Unit::Annex *door = gateDoorOf(*unit)) {
            doors.insert(door->unit.get());
            Doorway doorway;
            doorway.center = unit->position() + door->offset;
            doorway.halfX = door->unit->data()->Size.x * Constants::TILE_SIZE_F;
            doorway.halfY = door->unit->data()->Size.y * Constants::TILE_SIZE_F;
            doorway.depth = doorway.center.toScreen().y;
            if (doorway.halfX > doorway.halfY) {
                doorway.along = 0;
            } else if (doorway.halfY > doorway.halfX) {
                doorway.along = 1;
            }
            // The door and what of the posts next to it can be in front of a unit
            doorway.halfLength = std::max(doorway.halfX, doorway.halfY) + Constants::TILE_SIZE_F;
            doorways.push_back(doorway);
        }
    }

    std::vector<DrawPiece> pieces;
    pieces.reserve(units.size());
    for (const Unit::Ptr &unit : units) {
        if (doors.count(unit.get())) {
            continue;
        }

        if (gateDoorOf(*unit)) {
            const std::vector<ScreenPos> offsets = unit->renderer().partOffsets();
            bool decorated = false;
            for (const ScreenPos &offset : offsets) {
                // Offsets are in the image, y down
                const MapPos at = unit->position() + ScreenPos(offset.x, -offset.y).toMap(0.f);
                DrawPiece piece;
                piece.unit = unit;
                piece.depth = at.toScreen().y;
                piece.x = at.toScreen().x;
                piece.whole = false;
                piece.partOffset = offset;
                piece.decorations = offset == ScreenPos(0, 0);
                decorated = decorated || piece.decorations;
                pieces.push_back(piece);
            }
            if (!offsets.empty()) {
                if (!decorated) {
                    pieces[pieces.size() - offsets.size()].decorations = true;
                }
                continue;
            }
        }

        DrawPiece piece;
        piece.unit = unit;
        piece.depth = MapPositionSorter::depth(unit);
        piece.x = unit->position().toScreen().x;
        const MapPos position = unit->position();
        const float radius = unit->data()->Size.x * Constants::TILE_SIZE_F;
        // Only what walks through: walls and buildings next to the gate are
        // blocks like its posts, sorted the same way
        const bool walks = unit->data()->Type < genie::Unit::BuildingType && unit->data()->Speed > 0.f;
        for (const Doorway &doorway : doorways) {
            if (!walks) {
                break;
            }
            const float dx = position.x - doorway.center.x;
            const float dy = position.y - doorway.center.y;
            // The door is two tiles long, so its middle doesn't say what is in
            // front of it: what side of the gate the unit is on does
            static constexpr float Reach = 3.f * Constants::TILE_SIZE_F; // tall units reach over it from there
            static constexpr float Step = 0.01f;
            int side = 0; // 1 in front, -1 behind
            if (std::abs(dx) <= doorway.halfX + radius && std::abs(dy) <= doorway.halfY + radius) {
                side = 1; // in the doorway: on top of the door
            } else if (doorway.along == 0 && std::abs(dx) <= doorway.halfLength && std::abs(dy) <= Reach) {
                side = dy < 0.f ? 1 : -1;
            } else if (doorway.along == 1 && std::abs(dy) <= doorway.halfLength && std::abs(dx) <= Reach) {
                side = dx > 0.f ? 1 : -1;
            }
            if (side > 0) {
                piece.depth = std::min(piece.depth, doorway.depth - Step);
            } else if (side < 0) {
                piece.depth = std::max(piece.depth, doorway.depth + Step);
            }
        }
        pieces.push_back(piece);
    }

    // Back to front; the units come in sorted, so equal ones keep that order
    std::stable_sort(pieces.begin(), pieces.end(), [](const DrawPiece &a, const DrawPiece &b) {
        if (a.depth != b.depth) {
            return a.depth > b.depth;
        }
        return a.x > b.x;
    });
    return pieces;
}

void UnitsRenderer::begin(const std::shared_ptr<IRenderTarget> &renderTarget)
{
    if (!m_outlineOverlay || m_outlineOverlay->getSize() != renderTarget->getSize()) {
        m_outlineOverlay = renderTarget->createTextureTarget(renderTarget->getSize());
    }

    m_outlineOverlay->clear(Drawable::Transparent);

    CameraPtr camera = renderTarget->camera();

    std::shared_ptr<UnitManager> unitManager = m_unitManager.lock();
    if (camera->targetPosition() != m_previousCameraPos) {
        for (const Unit::Ptr &unit : unitManager->units()) {
            unit->isVisible = false;
        }
        for (const Missile::Ptr &missile : unitManager->missiles()) {
            missile->isVisible = false;
        }
        for (const StaticEntity::Ptr &entity : unitManager->staticEntities()) {
            if (!entity->isDoppleganger()) {
                entity->isVisible = false;
            }
        }
    }
}

void UnitsRenderer::render(const std::shared_ptr<IRenderTarget> &renderTarget, const std::vector<std::shared_ptr<Entity>> &visible)
{
    std::shared_ptr<VisibilityMap> visibilityMap = m_visibilityMap.lock();
    std::shared_ptr<UnitManager> unitManager = m_unitManager.lock();

    REQUIRE(unitManager, return);
    REQUIRE(visibilityMap, return);

    CameraPtr camera = renderTarget->camera();

    std::vector<Unit::Ptr> visibleUnits;
    std::vector<Missile::Ptr> visibleMissiles;
    for (const std::shared_ptr<Entity> &entity : visible) {
        if (!entity) {
            WARN << "got dead entity";
            continue;
        }

        const VisibilityMap::Visibility visibility = visibilityMap->visibilityAt(entity->position());
        if (visibility == VisibilityMap::Unexplored) {
            continue;
        }

        if (entity->isUnit()) {
            Unit::Ptr unit = Unit::fromEntity(entity);

            if (unit->garrisonedIn.lock() != nullptr) {
                continue;
            }

            if (visibility == VisibilityMap::Visible) {
                entity->isVisible = true;
                visibleUnits.push_back(unit);
                entity->renderer().render(*renderTarget, camera->absoluteScreenPos(entity->position()), RenderType::Shadow);

                continue;
            }

            if (visibility != VisibilityMap::Explored && !unit->data()->FogVisibility) {
                continue;
            }

            entity->isVisible = true;

            entity->renderer().render(*renderTarget, camera->absoluteScreenPos(entity->position()), RenderType::InTheShadows);

            continue;
        }

        if (entity->isMissile()) {
            Missile::Ptr missile = Missile::fromEntity(entity);
            if (visibility != VisibilityMap::Visible) {
                continue;
            }

            entity->isVisible = true;

            MapPos shadowPosition = entity->position();
            shadowPosition.z = entity->map()->elevationAt(shadowPosition);
            entity->renderer().render(*renderTarget, camera->absoluteScreenPos(shadowPosition), RenderType::Shadow);

            visibleMissiles.push_back(missile);

            continue;
        }

        if (entity->isDoppleganger()) {
            Player::Ptr humanPlayer = unitManager->humanPlayer();
            REQUIRE(humanPlayer, continue);

            DopplegangerEntity::Ptr doppleganger = DopplegangerEntity::fromEntity(entity);

            // Don't render the unit if it can see the real unit
            if (humanPlayer->canSeeUnitsFor(doppleganger->ownerID)) {
                continue;
            }

            entity->renderer().render(*renderTarget, camera->absoluteScreenPos(entity->position()), RenderType::InTheShadows);
        }

        if (entity->isDecayingEntity()) {
            if (entity->isDoppleganger()) {
                DBG << entity->debugName;
            }
            if (visibility == VisibilityMap::Visible) {
                entity->renderer().render(*renderTarget, camera->absoluteScreenPos(entity->position()), RenderType::Base);
            } else {
                entity->renderer().render(*renderTarget, camera->absoluteScreenPos(entity->position()), RenderType::InTheShadows);
            }

            entity->isVisible = true;
        }
    }
    std::sort(visibleUnits.begin(), visibleUnits.end(), MapPositionSorter());

    for (const Unit::Ptr &unit : visibleUnits) {
        const ScreenPos unitPosition = camera->absoluteScreenPos(unit->position());
        if (!(unit->data()->OcclusionMode & genie::Unit::OccludeOthers)) {
            unit->renderer().render(*m_outlineOverlay, unitPosition, RenderType::Outline);
        } else {
            unit->renderer().render(*m_outlineOverlay, unitPosition, RenderType::BuildingAlpha);

        }
    }
    std::reverse(visibleUnits.begin(), visibleUnits.end());

    for (const DrawPiece &piece : drawPieces(visibleUnits)) {
        const Unit::Ptr &unit = piece.unit;
        const int blinkTimeLeft = unitManager->targetBlinkTimeLeft(unit->id);

        const bool blinkingAsTarget = blinkTimeLeft > 0 &&
                (((blinkTimeLeft) / 500) % 2 != 0) &&
                unit->isAlive();

        if (piece.decorations && (blinkingAsTarget || unitManager->selected().contains(unit))) {
            Drawable::Circle circle;
            circle.filled = false;
            circle.borderSize = 1;

            double width = unit->data()->OutlineSize.x * Constants::TILE_SIZE_HORIZONTAL;
            double height =  unit->data()->OutlineSize.y * Constants::TILE_SIZE_VERTICAL;

            if (unit->data()->ObstructionType == genie::Unit::UnitObstruction) {
                width /= 2.;
                height /= 2.;
            } else {
                circle.pointCount = 4;
            }

#ifdef DEBUG_PATHFINDING
            rect.setFillColor(sf::Color::Transparent);
            rect.setOutlineColor(sf::Color::White);
            rect.setOutlineThickness(1);
            rect.setSize(unit->clearanceSize());
            rect.setPosition(camera->absoluteScreenPos(unit->position()));// + unit->rect().topLeft());
            m_outlineOverlay->draw(rect);
#endif

            ScreenPos pos = camera->absoluteScreenPos(unit->position());

            if (unit->data()->ObstructionType == genie::Unit::UnitObstruction) {
                circle.center = ScreenPos(pos.x - width, pos.y - height);
                circle.radius = width;
                circle.aspectRatio = height / width;
                circle.borderColor = Drawable::Black;
                renderTarget->draw(circle);

                if (blinkingAsTarget) {
                    circle.borderColor = Drawable::Green;
                } else {
                    circle.borderColor = Drawable::White;
                }
                circle.borderSize = 2;
                circle.center = ScreenPos(pos.x - width, pos.y - height + 1);
                renderTarget->draw(circle);
            } else {
                // The footprint on the ground; not always square (gates are 4x1)
                const float halfX = unit->data()->OutlineSize.x * Constants::TILE_SIZE;
                const float halfY = unit->data()->OutlineSize.y * Constants::TILE_SIZE;
                const MapPos center = unit->position();
                const MapPos corners[4] = {
                    MapPos(center.x - halfX, center.y - halfY, center.z),
                    MapPos(center.x + halfX, center.y - halfY, center.z),
                    MapPos(center.x + halfX, center.y + halfY, center.z),
                    MapPos(center.x - halfX, center.y + halfY, center.z),
                };

                sf::ConvexShape shape(4);
                for (int i = 0; i < 4; i++) {
                    const ScreenPos corner = camera->absoluteScreenPos(corners[i]);
                    shape.setPoint(i, sf::Vector2f(corner.x, corner.y));
                }
                shape.setFillColor(sf::Color::Transparent);
                shape.setOutlineColor(sf::Color::Black);
                shape.setOutlineThickness(1);
                renderTarget->draw(shape);

                shape.move(0, 1);
                shape.setOutlineColor(blinkingAsTarget ? sf::Color::Green : sf::Color::White);
                shape.setOutlineThickness(2);
                renderTarget->draw(shape);
            }

            // TODO: figure out what this is used for in which games
//            bool showOutline = false;
            bool showHealthbar = false;
            switch(unit->data()->SelectionEffect) {
            case genie::Unit::ShowHPHideOutline:
//                showOutline = false;
                showHealthbar = true;
                break;
            case genie::Unit::ShowHPShowOutline:
//                showOutline = true;
                showHealthbar = true;
                break;
            case genie::Unit::HideHPHideOutline:
//                showOutline = false;
                showHealthbar = false;
                break;
            case genie::Unit::HideHPShowOutline:
//                showOutline = true;
                showHealthbar = false;
                break;
            default:
                WARN << "invalid selection effect" << unit->data()->SelectionEffect;
                break;
            }

            // draw health indicator
            if (showHealthbar) {
                pos.x -= Constants::TILE_SIZE_HORIZONTAL / 8.f;
                pos.y -= height + Constants::TILE_SIZE_HEIGHT * unit->data()->HPBarHeight;

                Drawable::Rect healthBar;
                healthBar.rect.setTopLeft(pos);
                healthBar.borderSize = 0;
                healthBar.filled = true;

                if (unit->healthLeft() < 1.) {
                    healthBar.fillColor = Drawable::Red;
                    healthBar.rect.setSize(Size(Constants::TILE_SIZE_HORIZONTAL / 4., 2));
                    m_outlineOverlay->draw(healthBar);
                }

                healthBar.fillColor = Drawable::Green;
                healthBar.rect.setSize(Size(unit->healthLeft() * Constants::TILE_SIZE_HORIZONTAL / 4., 2));
                m_outlineOverlay->draw(healthBar);
            }
        }

        const ScreenPos pos = camera->absoluteScreenPos(unit->position());
        if (piece.whole) {
            unit->renderer().render(*renderTarget, pos, RenderType::Base);
        } else {
            unit->renderer().renderPart(*renderTarget, pos, RenderType::Base, piece.partOffset);
        }


#ifdef DEBUG_PATHFINDING
        ActionPtr action = unit->actions.currentAction();
        if (action && action->type == IAction::Type::Move) {
            std::shared_ptr<ActionMove> moveAction = std::static_pointer_cast<ActionMove>(action);

            sf::CircleShape circle;
            circle.setRadius(2);
//            circle.setScale(1, 0.5);
            circle.setFillColor(sf::Color::Black);
            circle.setOutlineColor(sf::Color::White);
            circle.setOutlineThickness(1);
            for (const MapPos &p : moveAction->path()) {
                ScreenPos pointPos = camera->absoluteScreenPos(p);
                circle.setPosition(pointPos.x, pointPos.y);
                m_outlineOverlay->draw(circle);
            }
        }
#endif
    }

#ifdef DEBUG_PATHFINDING
    for (const Unit::Ptr &unit : visibleUnits) {
        sf::CircleShape circle;
        ScreenPos pos = camera->absoluteScreenPos(unit->position());
        circle.setPosition(pos.x, pos.y);
        circle.setRadius(5);
        circle.setScale(1, 0.5);
        circle.setOutlineColor(sf::Color::White);
        renderTarget->draw(circle);
    }
#endif

    for (const Missile::Ptr &missile : visibleMissiles) {
        missile->renderer().render(*renderTarget, camera->absoluteScreenPos(missile->position()), RenderType::Base);
    }
}

void UnitsRenderer::display(const std::shared_ptr<IRenderTarget> &renderTarget)
{
    std::shared_ptr<UnitManager> unitManager = m_unitManager.lock();
    REQUIRE(unitManager, return);

    CameraPtr camera = renderTarget->camera();

    const MoveTargetMarker::Ptr &marker = unitManager->moveTargetMarker();
    marker->renderer->render(*renderTarget,
                                          camera->absoluteScreenPos(marker->position()),
                                          RenderType::Base);


    if (unitManager->state() == UnitManager::State::PlacingBuilding || unitManager->state() == UnitManager::State::PlacingWall) {
//        DBG << "placing buildings" << m_buildingsToPlace.size();
        const std::vector<UnplacedBuilding> &buildingsToPlace = unitManager->buildingsToPlace();

        if (buildingsToPlace.size() == 1) {
            const double width = buildingsToPlace[0].data->OutlineSize.x * Constants::TILE_SIZE_HORIZONTAL + 1;
            const double height =  buildingsToPlace[0].data->OutlineSize.y * Constants::TILE_SIZE_VERTICAL + 1;

            Drawable::Circle circle;
            circle.filled = false;
            circle.borderSize = 1;
            circle.radius = width;
            circle.pointCount = 4;
            circle.aspectRatio = height / width;

            ScreenPos pos = camera->absoluteScreenPos(buildingsToPlace[0].position);


            circle.center = ScreenPos(pos.x - width, pos.y - height + 1);
            circle.borderColor = Drawable::Black;
            renderTarget->draw(circle);

            circle.center = ScreenPos(pos.x - width, pos.y - height);
            circle.borderColor = Drawable::White;
            renderTarget->draw(circle);
        }

        for (const UnplacedBuilding &building : buildingsToPlace) {
            building.graphic->setOrientation(building.orientation);
            building.graphic->render(*renderTarget,
                                        camera->absoluteScreenPos(building.position),
                                        building.canPlace ? RenderType::ConstructAvailable : RenderType::ConstructUnavailable);
        }
    }

#ifdef DEBUG_PATHFINDING
    for (size_t i=0; i<ActionMove::testedPoints.size(); i++) {
        const MapPos &mpos = ActionMove::testedPoints[i];
        sf::CircleShape circle;
        ScreenPos pos = camera->absoluteScreenPos(mpos);
        circle.setPosition(pos.x, pos.y);
        circle.setRadius(2);
        int col = 128 * i / ActionMove::testedPoints.size() + 128;
        circle.setFillColor(sf::Color(128 + col, 255 - col, 255, 128));
        circle.setOutlineColor(sf::Color::Transparent);
        renderTarget->draw(circle);
    }
#endif

    m_outlineOverlay->display();

    {
        // this is a bit wrong, on bright buildings it's almost not visible,
        // but haven't found a better solution other than writing a custom shader (and I'm lazy)
        renderTarget->draw(m_outlineOverlay, sf::BlendAdd);
    }

}

void UnitsRenderer::setUnitManager(const std::shared_ptr<UnitManager> &unitManager)
{
    m_unitManager = unitManager;
}
