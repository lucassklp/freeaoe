#pragma once

#include "core/Types.h"

#include <memory>
#include <vector>

class IRenderTarget;
struct Entity;
struct MoveTargetMarker;
struct Player;
struct VisibilityMap;
class UnitManager;
struct Unit;

class UnitsRenderer
{
public:
    /// What is drawn in one go: a unit, or a part of the graphic of a big one
    struct DrawPiece {
        std::shared_ptr<Unit> unit;
        float depth = 0.f; // higher is further back
        float x = 0.f;
        bool whole = true;
        ScreenPos partOffset;
        bool decorations = true; // the selection outline etc.
    };
    /// The order to draw these in, back to front (the units sorted by MapPositionSorter)
    static std::vector<DrawPiece> drawPieces(const std::vector<std::shared_ptr<Unit>> &units);

    void begin(const std::shared_ptr<IRenderTarget> &renderTarget);
    void render(const std::shared_ptr<IRenderTarget> &renderTarget, const std::vector<std::shared_ptr<Entity> > &visible);
    void display(const std::shared_ptr<IRenderTarget> &renderTarget);

    void setUnitManager(const std::shared_ptr<UnitManager> &unitManager);
    void setVisibilityMap(const std::weak_ptr<VisibilityMap> &visibilityMap) { m_visibilityMap = visibilityMap; }

private:
    std::weak_ptr<VisibilityMap> m_visibilityMap;
    std::shared_ptr<IRenderTarget> m_outlineOverlay;
    std::weak_ptr<Player> m_player;
    std::weak_ptr<UnitManager> m_unitManager;
    MapPos m_previousCameraPos;
};

