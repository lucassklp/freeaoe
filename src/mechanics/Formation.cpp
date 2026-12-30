#include "Formation.h"

#include "Map.h"
#include "Unit.h"
#include "UnitManager.h"
#include "actions/ActionMove.h"
#include "core/Constants.h"
#include "core/Utility.h"
#include "mechanics/pathfinding/FlowField.h"
#include "mechanics/pathfinding/GridAStar.h"

#include <genie/dat/Unit.h>

#include <algorithm>
#include <cmath>
#include <map>

namespace {

constexpr float Tile = Constants::TILE_SIZE_F;

float flatDistance(const MapPos &a, const MapPos &b) noexcept
{
    return util::hypot(a.x - b.x, a.y - b.y);
}

float radiusOf(const Unit &unit) noexcept
{
    return std::max(unit.data()->Size.x, unit.data()->Size.y) * Constants::TILE_SIZE_F;
}

/// How many side by side in a row of a line: wide and shallow
size_t lineColumns(const size_t count) noexcept
{
    if (count <= 2) {
        return std::max<size_t>(count, 1);
    }
    return std::clamp<size_t>(size_t(std::ceil(std::sqrt(2.f * float(count)))), 2, 20);
}

/// Rows from the front, each rank starting a new row, the rows centred
/// across. Every other row shifted half a step if staggered.
void addRows(const Formation::RankCounts &counts, const size_t columns, const float rowStep, const float columnStep, const bool stagger, const float acrossShift, Formation::RankSlots &slots) noexcept
{
    int row = 0;
    for (size_t rank = 0; rank < Formation::RankCount; rank++) {
        const size_t count = counts[rank];
        for (size_t first = 0; first < count; first += columns) {
            const size_t inRow = std::min(columns, count - first);
            const float shift = (stagger && row % 2) ? columnStep / 2.f : 0.f;
            for (size_t i = 0; i < inRow; i++) {
                const float across = (float(i) - float(inRow - 1) / 2.f) * columnStep + shift + acrossShift;
                slots[rank].emplace_back(-row * rowStep, across);
            }
            row++;
        }
    }
}

/// The slots of one ring of a square side x side, from the outside (ring 0),
/// around it starting at the front left corner
std::vector<MapPos> boxRing(const int side, const int ring, const float spacing) noexcept
{
    const float half = float(side - 1) / 2.f;
    const int lo = ring;
    const int hi = side - 1 - ring;
    std::vector<MapPos> slots;
    if (lo > hi) {
        return slots;
    }
    if (lo == hi) {
        slots.emplace_back(0.f, 0.f);
        return slots;
    }
    std::vector<std::pair<int, int>> cells; // (row from the front, column from the left)
    for (int c = lo; c < hi; c++) { cells.emplace_back(lo, c); }
    for (int r = lo; r < hi; r++) { cells.emplace_back(r, hi); }
    for (int c = hi; c > lo; c--) { cells.emplace_back(hi, c); }
    for (int r = hi; r > lo; r--) { cells.emplace_back(r, lo); }
    for (const std::pair<int, int> &cell : cells) {
        slots.emplace_back((half - cell.first) * spacing, (cell.second - half) * spacing);
    }
    return slots;
}

/// A hollow square: melee on the outer rings, then ranged, the rest in the
/// middle. Each kind starts on a ring of its own, and one that doesn't fill
/// its last ring is spread around it.
void addBox(const Formation::RankCounts &counts, const float spacing, Formation::RankSlots &slots) noexcept
{
    // The smallest square where they fit like that
    int side = 2;
    for (;; side++) {
        int ring = 0;
        bool fits = true;
        for (size_t rank = 0; rank < Formation::RankCount && fits; rank++) {
            size_t left = counts[rank];
            while (left > 0) {
                const size_t capacity = boxRing(side, ring, spacing).size();
                if (capacity == 0) {
                    fits = false;
                    break;
                }
                left -= std::min(left, capacity);
                ring++;
            }
        }
        if (fits) {
            break;
        }
    }

    int ring = 0;
    for (size_t rank = 0; rank < Formation::RankCount; rank++) {
        size_t left = counts[rank];
        while (left > 0) {
            const std::vector<MapPos> ringSlots = boxRing(side, ring++, spacing);
            const size_t take = std::min(left, ringSlots.size());
            for (size_t i = 0; i < take; i++) {
                slots[rank].push_back(ringSlots[size_t((float(i) + 0.5f) * float(ringSlots.size()) / float(take))]);
            }
            left -= take;
        }
    }
}

/// Moves them all so the middle of the whole is at (0, 0)
void centre(Formation::RankSlots &slots) noexcept
{
    float minX = std::numeric_limits<float>::max(), maxX = std::numeric_limits<float>::lowest();
    float minY = minX, maxY = maxX;
    for (const std::vector<MapPos> &rank : slots) {
        for (const MapPos &slot : rank) {
            minX = std::min(minX, slot.x);
            maxX = std::max(maxX, slot.x);
            minY = std::min(minY, slot.y);
            maxY = std::max(maxY, slot.y);
        }
    }
    if (minX > maxX) {
        return;
    }
    const float midX = (minX + maxX) / 2.f;
    const float midY = (minY + maxY) / 2.f;
    for (std::vector<MapPos> &rank : slots) {
        for (MapPos &slot : rank) {
            slot.x -= midX;
            slot.y -= midY;
        }
    }
}

bool insideMap(const Map &map, const MapPos &pos) noexcept
{
    const Size size = map.pixelSize();
    return pos.x >= 0.f && pos.y >= 0.f && pos.x < size.width && pos.y < size.height;
}

/// The closest spot to wanted (looked for in rings around it) where check
/// says yes; wanted itself if there is none
template<typename Check>
MapPos closestWhere(const MapPos &wanted, const float step, const Check &check) noexcept
{
    if (check(wanted)) {
        return wanted;
    }
    for (int ring = 1; ring <= 16; ring++) {
        const float radius = ring * step;
        const int around = std::max(8, int(2.f * float(M_PI) * radius / step));
        for (int i = 0; i < around; i++) {
            const float angle = 2.f * float(M_PI) * i / around;
            const MapPos spot(wanted.x + std::cos(angle) * radius, wanted.y + std::sin(angle) * radius, wanted.z);
            if (check(spot)) {
                return spot;
            }
        }
    }
    return wanted;
}

} // namespace

bool Formation::canJoin(const Unit &unit) noexcept
{
    const genie::Unit *data = unit.data();
    if (!data || data->Speed <= 0.f || !unit.isAlive()) {
        return false;
    }
    if (data->Trait & genie::Unit::NoFormationTrait) {
        return false;
    }
    switch (data->Class) {
    case genie::Unit::Civilian:
    case genie::Unit::TradeBoat:
    case genie::Unit::TransportBoat:
    case genie::Unit::FishingBoat:
    case genie::Unit::Warship:
    case genie::Unit::BoardingBoat:
        return false;
    default:
        break;
    }
    return data->CombatLevel == genie::Unit::SoldierCombatLevel ||
           data->CombatLevel == genie::Unit::PriestMonkCombatLevel ||
           data->InterfaceKind == genie::Unit::SoldiersInterface ||
           data->InterfaceKind == genie::Unit::MonksInterface;
}

Formation::Rank Formation::rankOf(const genie::Unit &data) noexcept
{
    switch (data.Class) {
    case genie::Unit::Monk:
    case genie::Unit::MonkWithRelic:
    case genie::Unit::Healer:
    case genie::Unit::SiegeWeapon:
    case genie::Unit::UnpackedSiegeUnit:
    case genie::Unit::PackedUnit:
    case genie::Unit::Petard:
    case genie::Unit::King:
        return Back;
    default:
        break;
    }
    if (data.Combat.MaxRange > 1.f) {
        return Middle;
    }
    return Front;
}

Formation::RankSlots Formation::layout(const FormationType type, const RankCounts &counts, const float spacing) noexcept
{
    RankSlots slots;
    const size_t total = counts[0] + counts[1] + counts[2];
    if (total == 0 || spacing <= 0.f) {
        return slots;
    }

    switch (type) {
    case FormationType::Box:
        addBox(counts, spacing, slots);
        break;
    case FormationType::Staggered:
        addRows(counts, lineColumns(total), spacing * 1.5f, spacing * 2.f, true, 0.f, slots);
        break;
    case FormationType::Flank: {
        RankCounts leftHalf, rightHalf;
        size_t halfTotal = 0;
        for (size_t rank = 0; rank < RankCount; rank++) {
            leftHalf[rank] = (counts[rank] + 1) / 2;
            rightHalf[rank] = counts[rank] / 2;
            halfTotal = std::max(halfTotal, leftHalf[rank]);
        }
        const size_t leftTotal = leftHalf[0] + leftHalf[1] + leftHalf[2];
        const size_t columns = lineColumns(leftTotal);
        const float halfWidth = float(columns - 1) * spacing;
        const float gap = std::max(4.f * Tile, halfWidth);
        // Each half centred on its own side, the gap between their edges
        const float shift = (halfWidth + gap) / 2.f + spacing / 2.f;
        addRows(leftHalf, columns, spacing, spacing, false, -shift, slots);
        addRows(rightHalf, columns, spacing, spacing, false, shift, slots);
        break;
    }
    case FormationType::Line:
    default:
        addRows(counts, lineColumns(total), spacing, spacing, false, 0.f, slots);
        break;
    }

    centre(slots);
    return slots;
}

MapPos Formation::rotated(const MapPos &offset, const float facing) noexcept
{
    const float c = std::cos(facing);
    const float s = std::sin(facing);
    return MapPos(offset.x * c - offset.y * s, offset.x * s + offset.y * c, offset.z);
}

std::vector<MapPos> Formation::placeSlots(const pathfinding::SearchRules &rules, Map &map, const MapPos &center, const std::vector<MapPos> &offsets, const float facing, const float spacing) noexcept
{
    pathfinding::SearchRules walker = rules;
    walker.units.clear();

    std::vector<MapPos> placed;
    placed.reserve(offsets.size());
    const auto good = [&](const MapPos &spot) {
        if (!insideMap(map, spot) || !walker.pointPassable(spot.x, spot.y) || !walker.lineClear(center, spot)) {
            return false;
        }
        for (const MapPos &other : placed) {
            if (flatDistance(other, spot) < spacing * 0.75f) {
                return false;
            }
        }
        return true;
    };

    for (const MapPos &offset : offsets) {
        const MapPos turned = rotated(offset, facing);
        MapPos spot(center.x + turned.x, center.y + turned.y, center.z);
        spot = closestWhere(spot, spacing / 2.f, good);
        if (!good(spot)) {
            spot = center; // nowhere near, they'll stand around the middle
        }
        spot.z = map.elevationAt(spot);
        placed.push_back(spot);
    }
    return placed;
}

std::shared_ptr<Formation> Formation::create(const FormationType type, const std::vector<std::shared_ptr<Unit>> &units, const MapPos &target, const std::shared_ptr<Map> &map, const std::optional<float> facing) noexcept
{
    if (!map) {
        return nullptr;
    }

    std::vector<std::shared_ptr<Unit>> members;
    for (const std::shared_ptr<Unit> &unit : units) {
        if (unit && canJoin(*unit)) {
            members.push_back(unit);
        }
    }
    if (members.size() < 2) {
        return nullptr;
    }
    // The same however they were picked
    std::sort(members.begin(), members.end(), [](const std::shared_ptr<Unit> &a, const std::shared_ptr<Unit> &b) { return a->id < b->id; });

    std::shared_ptr<Formation> formation(new Formation);
    formation->m_type = type;
    formation->m_map = map;

    size_t biggest = 0;
    MapPos groupCenter;
    RankCounts counts{};
    formation->m_marchSpeed = std::numeric_limits<float>::max();
    for (size_t i = 0; i < members.size(); i++) {
        const Unit &unit = *members[i];
        Member member;
        member.unit = members[i];
        member.unitId = unit.id;
        member.rank = rankOf(*unit.data());
        member.ownSpeed = unit.data()->Speed;
        formation->m_members.push_back(member);

        counts[member.rank]++;
        formation->m_marchSpeed = std::min(formation->m_marchSpeed, member.ownSpeed);
        groupCenter.x += unit.position().x;
        groupCenter.y += unit.position().y;
        if (radiusOf(unit) > radiusOf(*members[biggest])) {
            biggest = i;
        }
    }
    groupCenter.x /= members.size();
    groupCenter.y /= members.size();
    formation->m_spacing = spacingFor(radiusOf(*members[biggest]));

    const pathfinding::SearchRules rules = ActionMove::searchRulesFor(*members[biggest], *map);
    pathfinding::SearchRules walker = rules;
    walker.units.clear();
    const auto standable = [&](const MapPos &spot) {
        return insideMap(*map, spot) && walker.pointPassable(spot.x, spot.y);
    };

    formation->m_target = closestWhere(target, Tile / 2.f, standable);
    formation->m_target.z = map->elevationAt(formation->m_target);
    formation->m_formUpCenter = closestWhere(groupCenter, Tile / 2.f, standable);
    formation->m_formUpCenter.z = map->elevationAt(formation->m_formUpCenter);

    if (facing) {
        formation->m_facing = *facing;
    } else {
        const float distance = flatDistance(formation->m_formUpCenter, formation->m_target);
        formation->m_facing = distance > 1.f ? formation->m_formUpCenter.angleTo(formation->m_target) : 0.f;
    }

    const RankSlots offsets = layout(type, counts, formation->m_spacing);
    float extent = 0.f;
    for (const std::vector<MapPos> &rank : offsets) {
        for (const MapPos &offset : rank) {
            extent = std::max(extent, util::hypot(offset.x, offset.y));
        }
    }

    // Close by, there's no point in forming up first
    const bool formUp = flatDistance(formation->m_formUpCenter, formation->m_target) > 2.f * extent + 3.f * Tile;
    const MapPos &assignAround = formUp ? formation->m_formUpCenter : formation->m_target;

    // Who stands where: in each rank the ones that cross the others the least
    for (size_t rank = 0; rank < RankCount; rank++) {
        std::vector<size_t> inRank;
        std::vector<MapPos> positions;
        for (size_t i = 0; i < formation->m_members.size(); i++) {
            if (formation->m_members[i].rank == rank) {
                inRank.push_back(i);
                positions.push_back(members[i]->position());
            }
        }
        if (inRank.empty()) {
            continue;
        }
        std::vector<MapPos> spots;
        for (const MapPos &offset : offsets[rank]) {
            const MapPos turned = rotated(offset, formation->m_facing);
            spots.emplace_back(assignAround.x + turned.x, assignAround.y + turned.y);
        }
        const std::vector<int> assigned = pathfinding::assignSpots(positions, spots);
        for (size_t k = 0; k < inRank.size(); k++) {
            const int slot = assigned[k] >= 0 ? assigned[k] : int(k % offsets[rank].size());
            formation->m_members[inRank[k]].offset = offsets[rank][slot];
        }
    }

    for (size_t i = 0; i < members.size(); i++) {
        // A new order: what was queued after the old one is gone too
        members[i]->actions.m_actionQueue.clear();
    }

    if (formUp) {
        formation->formUp();

        // Already standing like that
        bool inPlace = true;
        for (size_t i = 0; i < members.size(); i++) {
            if (flatDistance(members[i]->position(), formation->m_members[i].destination) > Tile) {
                inPlace = false;
                break;
            }
        }
        if (inPlace) {
            formation->march();
        }
    } else {
        formation->march();
    }

    return formation;
}

void Formation::formUp() noexcept
{
    std::shared_ptr<Map> map = m_map.lock();
    if (!map) {
        m_phase = Phase::Done;
        return;
    }

    std::vector<size_t> active;
    std::vector<MapPos> offsets;
    std::shared_ptr<Unit> biggest;
    for (size_t i = 0; i < m_members.size(); i++) {
        std::shared_ptr<Unit> unit = m_members[i].unit.lock();
        if (m_members[i].left || !unit) {
            continue;
        }
        active.push_back(i);
        offsets.push_back(m_members[i].offset);
        if (!biggest || radiusOf(*unit) > radiusOf(*biggest)) {
            biggest = unit;
        }
    }
    if (active.empty()) {
        m_phase = Phase::Done;
        return;
    }

    const std::vector<MapPos> spots = placeSlots(ActionMove::searchRulesFor(*biggest, *map), *map, m_formUpCenter, offsets, m_facing, m_spacing);
    for (size_t k = 0; k < active.size(); k++) {
        Member &member = m_members[active[k]];
        std::shared_ptr<Unit> unit = member.unit.lock();
        member.destination = spots[k];
        member.arrived = false;
        member.stalledSince = -1;
        member.move = ActionMove::moveUnitTo(unit, spots[k]);
        if (member.move) {
            member.move->setGroup(this);
        }
        if (!member.move) {
            member.left = true;
            continue;
        }
        unit->actions.setCurrentAction(member.move);
    }

    m_phase = Phase::FormingUp;
    m_phaseStarted = -1;
}

void Formation::march() noexcept
{
    std::shared_ptr<Map> map = m_map.lock();
    if (!map) {
        m_phase = Phase::Done;
        return;
    }

    std::vector<size_t> active;
    std::vector<MapPos> offsets;
    std::vector<std::shared_ptr<Unit>> walkers;
    std::shared_ptr<Unit> biggest;
    m_marchSpeed = std::numeric_limits<float>::max();
    for (size_t i = 0; i < m_members.size(); i++) {
        std::shared_ptr<Unit> unit = m_members[i].unit.lock();
        if (m_members[i].left || !unit) {
            continue;
        }
        active.push_back(i);
        offsets.push_back(m_members[i].offset);
        walkers.push_back(unit);
        m_marchSpeed = std::min(m_marchSpeed, m_members[i].ownSpeed);
        if (!biggest || radiusOf(*unit) > radiusOf(*biggest)) {
            biggest = unit;
        }
    }
    if (active.empty()) {
        m_phase = Phase::Done;
        return;
    }

    const std::vector<MapPos> spots = placeSlots(ActionMove::searchRulesFor(*biggest, *map), *map, m_target, offsets, m_facing, m_spacing);

    // One field for each kind there are enough of, around all the spots
    float radius = m_spacing;
    for (const MapPos &spot : spots) {
        radius = std::max(radius, flatDistance(spot, m_target) + m_spacing / 2.f);
    }
    std::map<int, float> radiusByGround;
    for (const std::shared_ptr<Unit> &unit : walkers) {
        radiusByGround[unit->data()->TerrainRestriction] = radius;
    }
    const std::vector<std::shared_ptr<pathfinding::PathJob>> fields = UnitManager::requestGroupFields(walkers, m_target, radiusByGround, *map);

    for (size_t k = 0; k < active.size(); k++) {
        Member &member = m_members[active[k]];
        member.destination = spots[k];
        member.arrived = false;
        member.stalledSince = -1;
        member.retries = 0;
        member.backingOut = false;
        member.stuckMove.reset();
        member.breadcrumb = walkers[k]->position();
        member.lastCrumb = walkers[k]->position();
        member.move = ActionMove::moveUnitTo(walkers[k], spots[k]);
        if (member.move) {
            member.move->setGroup(this);
        }
        if (!member.move) {
            member.left = true;
            continue;
        }
        member.move->setSpeedLimit(m_marchSpeed);
        if (fields[k]) {
            member.move->followField(fields[k]);
        }
        walkers[k]->actions.setCurrentAction(member.move);
    }

    m_phase = Phase::Marching;
    m_phaseStarted = -1;
}

void Formation::updateMembers(const Time time) noexcept
{
    const float closeEnough = std::max(m_spacing, Tile);
    for (Member &member : m_members) {
        if (member.left || member.arrived) {
            continue;
        }
        std::shared_ptr<Unit> unit = member.unit.lock();
        if (!unit || !unit->isAlive()) {
            member.left = true;
            continue;
        }

        const ActionPtr &current = unit->actions.currentAction();
        if (member.move && current == member.move) {
            const MapPos position = unit->position();
            if (flatDistance(position, member.lastCrumb) >= Tile) {
                member.breadcrumb = member.lastCrumb;
                member.lastCrumb = position;
            }

            if (flatDistance(position, member.lastPosition) > 0.5f || member.stalledSince < 0) {
                member.lastPosition = position;
                member.stalledSince = time;
                continue;
            }
            const bool close = flatDistance(position, member.destination) < closeEnough;
            if (member.backingOut && time - member.stalledSince >= StalledTime) {
                // As far back as it gets: on again from here
                member.backingOut = false;
                if (close) {
                    member.arrived = true;
                    member.move.reset();
                    unit->actions.clearActionQueue();
                    faceForward(*unit);
                } else {
                    walkToDestination(member, unit);
                }
            } else if (close && !member.backingOut && time - member.stalledSince >= StalledTime) {
                // As close as it gets, somebody is in the way
                member.arrived = true;
                member.move.reset();
                unit->actions.clearActionQueue();
                faceForward(*unit);
            } else if (!close && m_phase == Phase::Marching && time - member.stalledSince >= StuckTime) {
                unstick(member, unit);
            }
            continue;
        }

        if (member.move && member.move->finished() && !current) {
            if (member.backingOut) {
                // Backed out, now on again
                member.backingOut = false;
                walkToDestination(member, unit);
                continue;
            }
            // Gave up, or stopped, far from its place (somebody standing in the way)
            if (m_phase == Phase::Marching && flatDistance(unit->position(), member.destination) > closeEnough) {
                unstick(member, unit);
                continue;
            }
            member.arrived = true;
            faceForward(*unit);
            continue;
        }

        // Something else to do now (or stopped)
        member.left = true;
        member.move.reset();
    }
}

void Formation::walkToDestination(Member &member, const std::shared_ptr<Unit> &unit) noexcept
{
    member.stalledSince = -1;
    member.move = ActionMove::moveUnitTo(unit, member.destination);
    if (!member.move) {
        member.left = true;
        return;
    }
    member.move->setGroup(this);
    if (member.stuckMove) {
        member.move->keepBlockersFrom(*member.stuckMove);
    }
    member.move->setSpeedLimit(m_marchSpeed);
    unit->actions.setCurrentAction(member.move);
}

void Formation::unstick(Member &member, const std::shared_ptr<Unit> &unit) noexcept
{
    if (member.retries >= MaxRetries) {
        // As far as it gets
        member.arrived = true;
        member.move.reset();
        unit->actions.clearActionQueue();
        faceForward(*unit);
        return;
    }
    member.retries++;

    // Who is around it now is in the way, the next walk keeps out of them
    if (member.move && !member.backingOut) {
        member.move->rememberBlockersAround();
        if (member.stuckMove && member.stuckMove != member.move) {
            member.move->keepBlockersFrom(*member.stuckMove);
        }
        member.stuckMove = member.move;
    }

    // Wedged in where it is: back the way it came first, a path from there
    // goes around what is in the way
    if (flatDistance(unit->position(), member.breadcrumb) > Tile / 2.f) {
        std::shared_ptr<ActionMove> back = ActionMove::moveUnitTo(unit, member.breadcrumb);
        if (back) {
            back->setGroup(this);
            if (member.stuckMove) {
                back->keepBlockersFrom(*member.stuckMove);
            }
            member.backingOut = true;
            member.stalledSince = -1;
            member.move = back;
            unit->actions.setCurrentAction(back);
            return;
        }
    }
    walkToDestination(member, unit);
}

void Formation::keepPace() noexcept
{
    std::vector<float> remaining;
    std::vector<size_t> walking;
    for (size_t i = 0; i < m_members.size(); i++) {
        Member &member = m_members[i];
        if (member.left || member.arrived || !member.move) {
            continue;
        }
        std::shared_ptr<Unit> unit = member.unit.lock();
        if (!unit) {
            continue;
        }
        if (member.backingOut) {
            member.move->setSpeedLimit(member.ownSpeed);
            continue;
        }
        walking.push_back(i);
        remaining.push_back(member.move->distanceLeft(unit->position()));
    }
    if (walking.empty()) {
        return;
    }

    std::vector<float> sorted = remaining;
    std::sort(sorted.begin(), sorted.end());
    const float median = sorted[sorted.size() / 2];

    for (size_t k = 0; k < walking.size(); k++) {
        Member &member = m_members[walking[k]];
        // Behind: catch up (as fast as it can), ahead: wait a bit for the others
        const float behind = remaining[k] - median;
        const float fastest = std::max(1.f, member.ownSpeed / m_marchSpeed);
        const float factor = std::clamp(1.f + behind / (4.f * Tile), 0.8f, fastest);
        member.move->setSpeedLimit(m_marchSpeed * factor);
    }
}

void Formation::faceForward(Unit &unit) const noexcept
{
    MapPos from = unit.position();
    from.z = 0.f;
    const MapPos to(from.x + std::cos(m_facing) * Tile, from.y + std::sin(m_facing) * Tile, 0.f);
    unit.setAngle(from.toScreen().angleTo(to.toScreen()));
}

void Formation::update(const Time time) noexcept
{
    if (m_phase == Phase::Done) {
        return;
    }
    if (m_phaseStarted < 0) {
        m_phaseStarted = time;
    }

    updateMembers(time);

    bool anyone = false;
    bool allThere = true;
    for (const Member &member : m_members) {
        if (member.left) {
            continue;
        }
        anyone = true;
        if (!member.arrived) {
            allThere = false;
        }
    }
    if (!anyone) {
        m_phase = Phase::Done;
        return;
    }

    switch (m_phase) {
    case Phase::FormingUp:
        if (allThere || time - m_phaseStarted >= FormUpTimeout) {
            march();
        }
        break;
    case Phase::Marching:
        if (allThere) {
            m_phase = Phase::Done;
            break;
        }
        keepPace();
        break;
    case Phase::Done:
        break;
    }
}

void Formation::remove(const Unit &unit) noexcept
{
    for (Member &member : m_members) {
        if (member.unitId == unit.id) {
            if (!member.left) {
                if (member.move) {
                    member.move->setSpeedLimit(std::numeric_limits<float>::infinity());
                }
                member.left = true;
                member.move.reset();
            }
        }
    }
}

bool Formation::contains(const Unit &unit) const noexcept
{
    for (const Member &member : m_members) {
        if (member.unitId == unit.id && !member.left) {
            return true;
        }
    }
    return false;
}

size_t Formation::memberCount() const noexcept
{
    size_t count = 0;
    for (const Member &member : m_members) {
        if (!member.left) {
            count++;
        }
    }
    return count;
}

std::vector<std::pair<size_t, MapPos>> Formation::destinations() const noexcept
{
    std::vector<std::pair<size_t, MapPos>> result;
    for (const Member &member : m_members) {
        if (member.left) {
            continue;
        }
        MapPos destination = member.destination;
        if (m_phase == Phase::FormingUp) {
            const MapPos turned = rotated(member.offset, m_facing);
            destination = MapPos(m_target.x + turned.x, m_target.y + turned.y, m_target.z);
        }
        result.emplace_back(member.unitId, destination);
    }
    return result;
}
