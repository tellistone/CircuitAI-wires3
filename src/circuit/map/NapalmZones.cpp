/*
 * NapalmZones.cpp
 *
 *  Burning ground (Firewalker, Inferno missile) that Zero-K's weapon_area_damage gadget reports to native AIs:
 *  low-health units path around it and, out of combat, walk out of it.
 */

#include "map/NapalmZones.h"
#include "CircuitAI.h"
#include "task/UnitTask.h"
#include "task/builder/BuilderTask.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "unit/CircuitUnit.h"
#include "unit/CircuitWDef.h"
#include "unit/enemy/EnemyUnit.h"
#include "util/Utils.h"
#include "spring/SpringMap.h"

#include "WeaponDef.h"
#include "json/json.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>

namespace circuit {

using namespace springai;

#define NAPALM_COMBAT_FRAMES	(FRAMES_PER_SEC * 3)   // a hit keeps a unit in combat this long
#define NAPALM_REORDER_FRAMES	(FRAMES_PER_SEC * 2)   // a walk-out order stands this long before another
#define NAPALM_MAX_HOLD_FRAMES	(FRAMES_PER_SEC * 60)  // a hold never outlasts this
#define NAPALM_MAX_ESCAPES		3  // walked out this often while the same fire burns: it waits for it to end
#define NAPALM_EXIT_DIRS		16
#define NAPALM_EXIT_STEP		16.f
#define NAPALM_EXIT_MAX			800.f

CNapalmZones::CNapalmZones(CCircuitAI* circuit, const Json::Value& root)
		: circuit(circuit)
{
	const Json::Value& napalm = root["napalm"];
	maxHealth = napalm.get("max_health", 1000.f).asFloat();
	margin = napalm.get("margin", 24.f).asFloat();
	pathCost = napalm.get("path_cost", 600.f).asFloat();
	circuit->DLOG("NAPALM config: max_health %.0f, margin %.0f, path_cost %.0f", maxHealth, margin, pathCost);
}

CNapalmZones::~CNapalmZones()
{
}

bool CNapalmZones::AddZone(const char* data)
{
	const char* sep = strchr(data, ':');
	if (sep == nullptr) {
		return false;
	}
	const std::string name(data, sep - data);
	SZone zone;
	float endFrame;
	zone.strength = 0.f;
	const int n = sscanf(sep + 1, "%f,%f,%f,%f,%f,%f", &zone.pos.x, &zone.pos.y, &zone.pos.z, &zone.radius,
			&endFrame, &zone.strength);
	if ((n < 5) || !(zone.radius > 0.f)) {
		return false;
	}
	zone.endFrame = (int)endFrame;
	const int frame = circuit->GetLastFrame();
	if (zone.endFrame <= frame) {
		circuit->DLOG("NAPALM skip %s at (%.0f, %.0f): ended at frame %i (now %i)", name.c_str(), zone.pos.x,
				zone.pos.z, zone.endFrame, frame);
		return true;
	}
	zone.weaponId = FindWeaponId(name);
	if (zone.weaponId >= 0) {
		napalmWeapons.insert(zone.weaponId);
	}

	// The same zone sent again (it came into sight again): update it
	for (SZone& z : zones) {
		if ((z.pos.SqDistance2D(zone.pos) < 1.f) && (std::fabs(z.radius - zone.radius) < 1.f)) {
			z = zone;
			RebuildPathCost();
			return true;
		}
	}
	zones.push_back(zone);
	RebuildPathCost();
	circuit->DLOG("NAPALM zone %s at (%.0f, %.0f) radius %.0f for %.1f s, strength %.1f (%i zones)", name.c_str(),
			zone.pos.x, zone.pos.z, zone.radius, (zone.endFrame - frame) / (float)FRAMES_PER_SEC, zone.strength,
			(int)zones.size());
	return true;
}

int CNapalmZones::FindWeaponId(const std::string& name)
{
	auto it = weaponIds.find(name);
	if (it != weaponIds.end()) {
		return it->second;
	}
	int id = -1;
	for (int i = 0; circuit->IsValidWeaponDefId(i); ++i) {
		WeaponDef* def = circuit->GetWeaponDef(i)->GetDef();
		if ((def != nullptr) && (name == def->GetName())) {
			id = i;
			break;
		}
	}
	weaponIds[name] = id;
	return id;
}

void CNapalmZones::RebuildPathCost()
{
	if (zones.empty()) {
		pathCostLayer = nullptr;
		return;
	}
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const int sizeX = pathfinder->GetPathMapXSize();
	const int sizeY = pathfinder->GetPathMapYSize();
	const float square = pathfinder->GetSquareSize();
	auto layer = std::make_shared<std::vector<float>>(sizeX * sizeY, 0.f);
	for (const SZone& z : zones) {
		// Cells whose centre is within the zone + margin + half a cell, so a path along the edge clears the fire
		const float range = z.radius + margin + square * 0.5f;
		const float sqRange = SQUARE(range);
		const int x1 = std::max(0, (int)((z.pos.x - range) / square));
		const int x2 = std::min(sizeX - 1, (int)((z.pos.x + range) / square));
		const int y1 = std::max(0, (int)((z.pos.z - range) / square));
		const int y2 = std::min(sizeY - 1, (int)((z.pos.z + range) / square));
		for (int y = y1; y <= y2; ++y) {
			const float cz = y * square + square * 0.5f;
			for (int x = x1; x <= x2; ++x) {
				const float cx = x * square + square * 0.5f;
				if (SQUARE(cx - z.pos.x) + SQUARE(cz - z.pos.z) <= sqRange) {
					(*layer)[y * sizeX + x] = pathCost;
				}
			}
		}
		// The cell under the centre always, however small the zone
		const int cx = std::min(sizeX - 1, std::max(0, (int)(z.pos.x / square)));
		const int cy = std::min(sizeY - 1, std::max(0, (int)(z.pos.z / square)));
		(*layer)[cy * sizeX + cx] = pathCost;
	}
	pathCostLayer = layer;
}

std::shared_ptr<const std::vector<float>> CNapalmZones::GetPathCost(CCircuitUnit* unit) const
{
	if ((pathCostLayer == nullptr) || !IsAvoider(unit)) {
		return nullptr;
	}
	return pathCostLayer;
}

bool CNapalmZones::IsInZone(const AIFloat3& pos, float extra) const
{
	for (const SZone& z : zones) {
		if (pos.SqDistance2D(z.pos) < SQUARE(std::max(0.f, z.radius + extra))) {
			return true;
		}
	}
	return false;
}

int CNapalmZones::GetZonesEnd(const AIFloat3& pos, float extra) const
{
	int end = -1;
	for (const SZone& z : zones) {
		if (pos.SqDistance2D(z.pos) < SQUARE(std::max(0.f, z.radius + extra))) {
			end = std::max(end, z.endFrame);
		}
	}
	return end;
}

bool CNapalmZones::IsAvoider(CCircuitUnit* unit) const
{
	if (!IsOn() || (unit->GetManager() == nullptr)) {
		return false;
	}
	CCircuitDef* cdef = unit->GetCircuitDef();
	if (!cdef->IsMobile() || cdef->IsAbleToFly() || (cdef->GetMobileId() < 0)) {
		return false;
	}
	return unit->GetUnit()->GetHealth() < maxHealth;
}

bool CNapalmZones::IsInCombat(CCircuitUnit* unit, int frame) const
{
	auto it = combatFrames.find(unit->GetId());
	if ((it != combatFrames.end()) && (frame < it->second + NAPALM_COMBAT_FRAMES)) {
		return true;
	}
	CEnemyInfo* target = unit->GetTarget();
	if (target != nullptr) {
		const float range = unit->GetFireRange() + 100.f;
		if (target->GetPos().SqDistance2D(unit->GetPos(frame)) < SQUARE(range)) {
			return true;
		}
	}
	return false;
}

bool CNapalmZones::IsJobInZone(CCircuitUnit* unit) const
{
	IUnitTask* task = unit->GetTask();
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::BUILDER)) {
		return false;
	}
	const AIFloat3& jobPos = static_cast<IBuilderTask*>(task)->GetPosition();
	if (!utils::is_valid(jobPos)) {
		return false;
	}
	// It builds from build distance: a job that far inside the fire can't be reached from outside
	return IsInZone(jobPos, margin - unit->GetCircuitDef()->GetBuildDistance());
}

bool CNapalmZones::IsWaiting(CCircuitUnit* unit, int frame) const
{
	auto it = escapes.find(unit->GetId());
	if ((it != escapes.end()) && (it->second.count >= NAPALM_MAX_ESCAPES) && (frame < it->second.untilFrame)) {
		return true;  // its task keeps sending it back in
	}
	return IsJobInZone(unit);
}

bool CNapalmZones::FindExit(CCircuitUnit* unit, const AIFloat3& pos, float extra, AIFloat3& outPos) const
{
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const int mobileId = unit->GetCircuitDef()->GetMobileId();
	const float width = CTerrainManager::GetTerrainWidth();
	const float height = CTerrainManager::GetTerrainHeight();
	float bestDist = std::numeric_limits<float>::max();
	for (int i = 0; i < NAPALM_EXIT_DIRS; ++i) {
		const float angle = 2.f * 3.14159265f * i / NAPALM_EXIT_DIRS;
		const AIFloat3 dir(std::cos(angle), 0.f, std::sin(angle));
		for (float d = NAPALM_EXIT_STEP; (d <= NAPALM_EXIT_MAX) && (d < bestDist); d += NAPALM_EXIT_STEP) {
			const AIFloat3 p = pos + dir * d;
			if ((p.x < 0.f) || (p.z < 0.f) || (p.x >= width) || (p.z >= height)) {
				break;
			}
			if (IsInZone(p, extra)) {
				continue;
			}
			if (pathfinder->IsMovable(mobileId, p)) {
				bestDist = d;
				outPos = p;
			}
			break;  // first point out of the fire this way: blocked or taken
		}
	}
	return bestDist < std::numeric_limits<float>::max();
}

void CNapalmZones::Escape(CCircuitUnit* unit, const AIFloat3& pos, float extra, int frame)
{
	AIFloat3 exitPos;
	if (!FindExit(unit, pos, extra, exitPos)) {
		return;
	}
	exitPos.y = circuit->GetMap()->GetElevationAt(exitPos.x, exitPos.z);
	TRY_UNIT(circuit, unit,
		unit->CmdMoveTo(exitPos, UNIT_CMD_OPTION, frame + FRAMES_PER_SEC * 10);
	)

	const int zonesEnd = GetZonesEnd(pos, extra);
	SEscapes& esc = escapes[unit->GetId()];
	if (frame >= esc.untilFrame) {
		esc.count = 0;
	}
	++esc.count;
	esc.untilFrame = std::max(esc.untilFrame, zonesEnd);

	auto it = holds.find(unit->GetId());
	if (it == holds.end()) {
		holds[unit->GetId()] = {unit->GetTask(), exitPos, frame, frame, false};
	} else {
		it->second.exitPos = exitPos;
		it->second.moveFrame = frame;
	}
	circuit->DLOG("NAPALM escape: %s #%i (%.0f hp) to (%.0f, %.0f), %.0f elmos, escape %i",
			unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), unit->GetUnit()->GetHealth(),
			exitPos.x, exitPos.z, pos.distance2D(exitPos), esc.count);
}

void CNapalmZones::Release(CCircuitUnit* unit, const char* reason)
{
	auto it = holds.find(unit->GetId());
	if (it == holds.end()) {
		return;
	}
	const bool isArrived = it->second.isArrived;
	const bool isSameTask = (it->second.task == unit->GetTask());
	holds.erase(it);
	circuit->DLOG("NAPALM release: %s #%i, %s", unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), reason);
	if (isArrived && isSameTask && (unit->GetTask() != nullptr)) {
		circuit->UnitIdle(unit);  // the idle it swallowed: its task carries on
	}
}

void CNapalmZones::Update()
{
	if (!IsOn()) {
		return;
	}
	const int frame = circuit->GetLastFrame();

	const size_t count = zones.size();
	zones.erase(std::remove_if(zones.begin(), zones.end(), [frame](const SZone& z) {
		return z.endFrame <= frame;
	}), zones.end());
	if (zones.size() != count) {
		RebuildPathCost();
	}
	for (auto it = combatFrames.begin(); it != combatFrames.end();) {
		it = (frame >= it->second + NAPALM_COMBAT_FRAMES) ? combatFrames.erase(it) : std::next(it);
	}
	for (auto it = escapes.begin(); it != escapes.end();) {
		it = (frame >= it->second.untilFrame) ? escapes.erase(it) : std::next(it);
	}

	// Held units: gone, retasked, or free to go back to work
	std::vector<std::pair<CCircuitUnit*, const char*>> releases;
	for (auto it = holds.begin(); it != holds.end();) {
		CCircuitUnit* unit = circuit->GetTeamUnit(it->first);
		if ((unit == nullptr) || unit->IsDead() || (unit->GetTask() != it->second.task)) {
			it = holds.erase(it);  // its new task commands it
			continue;
		}
		const SHold& hold = it->second;
		++it;
		const float extra = unit->GetCircuitDef()->GetRadius() + margin;
		if (frame >= hold.startFrame + NAPALM_MAX_HOLD_FRAMES) {
			releases.push_back({unit, "timeout"});
		} else if (zones.empty()) {
			releases.push_back({unit, "fire out"});
		} else if (hold.isArrived && !IsInZone(unit->GetPos(frame), extra) && !IsWaiting(unit, frame)) {
			releases.push_back({unit, "out"});
		}
	}
	for (auto& kv : releases) {
		Release(kv.first, kv.second);
	}

	if (zones.empty()) {
		return;
	}

	// Walk-outs: a low-health unit out of combat standing in the fire
	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		CCircuitDef* cdef = unit->GetCircuitDef();
		if (unit->IsDead() || !cdef->IsMobile() || cdef->IsAbleToFly() || (cdef->GetMobileId() < 0)) {
			continue;
		}
		IUnitTask* task = unit->GetTask();
		if ((task == nullptr) || (task->GetType() == IUnitTask::Type::PLAYER)
			|| (task->GetType() == IUnitTask::Type::NIL) || unit->IsPlanted())
		{
			continue;
		}
		const AIFloat3& pos = unit->GetPos(frame);
		const float extra = cdef->GetRadius() + margin * 0.5f;  // in: within half the margin; out: the full margin
		if (!IsInZone(pos, extra)) {
			continue;
		}
		if (!IsAvoider(unit) || IsInCombat(unit, frame)) {
			continue;
		}
		auto it = holds.find(unit->GetId());
		if ((it != holds.end()) && (frame < it->second.moveFrame + NAPALM_REORDER_FRAMES)
			&& !IsInZone(it->second.exitPos, extra))
		{
			continue;  // on its way out
		}
		Escape(unit, pos, cdef->GetRadius() + margin, frame);
	}
}

void CNapalmZones::OnUnitDamaged(CCircuitUnit* unit, int weaponId, float damage, bool isFriendlyFire)
{
	if (isFriendlyFire || (damage < 0.01f) || (napalmWeapons.find(weaponId) != napalmWeapons.end())) {
		return;
	}
	combatFrames[unit->GetId()] = circuit->GetLastFrame();
}

bool CNapalmZones::OnUnitIdle(CCircuitUnit* unit)
{
	auto it = holds.find(unit->GetId());
	if (it == holds.end()) {
		return false;
	}
	if (it->second.task != unit->GetTask()) {
		holds.erase(it);
		return false;
	}
	const int frame = circuit->GetLastFrame();
	const float extra = unit->GetCircuitDef()->GetRadius() + margin;
	if (zones.empty() || (!IsInZone(unit->GetPos(frame), extra) && !IsWaiting(unit, frame))) {
		holds.erase(it);  // out, and its job is clear of the fire: back to it now
		circuit->DLOG("NAPALM release: %s #%i, arrived", unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId());
		return false;
	}
	it->second.isArrived = true;  // waits outside the fire till it burns out or its job clears
	return true;
}

} // namespace circuit
