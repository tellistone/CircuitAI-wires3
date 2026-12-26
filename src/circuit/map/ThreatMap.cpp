/*
 * ThreatMap.cpp
 *
 *  Created on: Aug 25, 2015
 *      Author: rlcevg
 */

#include "map/ThreatMap.h"
#include "map/MapManager.h"
#include "module/AllyCover.h"
#include "setup/SetupManager.h"
#include "task/UnitTask.h"
#include "task/fighter/FighterTask.h"
#include "terrain/TerrainManager.h"
#include "unit/CircuitUnit.h"
#include "unit/ally/AllyUnit.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"
#include "util/Utils.h"
#include "json/json.h"

#include "Log.h"
#ifdef DEBUG_VIS
#include "Lua.h"
#endif

//#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cmath>
#include <limits>

namespace circuit {

using namespace springai;

#define THREAT_DECAY	1e-2f
#define THREAT_CLOAK	16.0f
#define VEL_EPSILON		1e-2f

CThreatMap::CThreatMap(CMapManager* manager, float decloakRadius)
		: manager(manager)
		, maxCount(0.f)
		, countLogFrame(0)
		, pThreatData(&threatData0)
		, drawAirSquad(nullptr)
		, drawPlain({nullptr, nullptr, nullptr, nullptr})
		, drawRaid({nullptr, nullptr, nullptr, nullptr})
		, isUpdating(false)
		, coverArray(nullptr)
		, coverBox({0, 0, 0, 0})
{
	CCircuitAI* circuit = manager->GetCircuit();
	areaData = circuit->GetTerrainManager()->GetAreaData();
	squareSize = circuit->GetTerrainManager()->GetConvertStoP();
	width = circuit->GetTerrainManager()->GetSectorXSize();
	height = circuit->GetTerrainManager()->GetSectorZSize();
	mapSize = width * height;

	rangeDefault = (DEFAULT_SLACK * 4) / squareSize;
	distCloak = (decloakRadius + DEFAULT_SLACK) / squareSize;

	const Json::Value& quota = circuit->GetSetupManager()->GetConfig()["quota"];
	// One value for both sides of every squad comparison: allied AIs share this map, whatever their own configs say
	constexpr float defCountPower = 0.025f;
	const Json::Value& qcount = quota.get("group_count_power", defCountPower);
	if (qcount.isNumeric()) {
		countPower = utils::clamp(qcount.asFloat(), 0.f, MAX_COUNT_POWER);  // out of range: CMilitaryManager logs it
	} else {
		circuit->LOG("CONFIG %s: quota.group_count_power must be a number 0..%g, using %g",
				circuit->GetSetupManager()->GetConfigName().c_str(), MAX_COUNT_POWER, defCountPower);
		countPower = defCountPower;
	}
	isCounting = (countPower > 0.f);

	// Shared map like group_count_power: the value of the AI that made it counts for all
	auto readQuota = [&](const char* key, float def, float lo, float hi) {
		const Json::Value& v = quota.get(key, def);
		if (v.isNumeric() && (v.asFloat() >= lo) && (v.asFloat() <= hi)) {
			return v.asFloat();
		}
		circuit->LOG("CONFIG %s: quota.%s must be a number %g..%g, using %g",
				circuit->GetSetupManager()->GetConfigName().c_str(), key, lo, hi, def);
		return def;
	};
	emptyShieldMod = readQuota("shield_empty_threat", 1.f, 0.f, 1.f);
	ammoTime = readQuota("shield_ammo_time", 10.f, 0.1f, 600.f);

	for (SThreatData* data : {&threatData0, &threatData1}) {
		data->airThreat.resize(mapSize, THREAT_BASE);
		data->surfThreat.resize(mapSize, THREAT_BASE);
		data->amphThreat.resize(mapSize, THREAT_BASE);
		data->cloakThreat.resize(mapSize, THREAT_BASE);
		data->shield.resize(mapSize, 0.f);
		data->shieldAmmo.resize(mapSize, 0.f);
		// Raid view: always its own layers (the multipliers come from behaviour.json, read after this). With every
		// multiplier at 1 they come out equal to surf and amph (FinishLayers)
		data->raidSurf.resize(mapSize, THREAT_BASE);
		data->raidAmph.resize(mapSize, THREAT_BASE);
		// Allied cover: always there (an AI of the ally team may ask for it after this map is made), all 0 while off
		data->cover.resize(mapSize, 0.f);
		data->coverBox = {0, 0, 0, 0};
		if (isCounting) {  // else no squad layers of their own (SetReadPointers)
			data->airSquad.resize(mapSize, THREAT_BASE);
			data->surfSquad.resize(mapSize, THREAT_BASE);
			data->amphSquad.resize(mapSize, THREAT_BASE);
			data->raidSurfSquad.resize(mapSize, THREAT_BASE);
			data->raidAmphSquad.resize(mapSize, THREAT_BASE);
		}
	}
	SetReadPointers(threatData0);
	drawAirThreat = threatData1.airThreat.data();
	drawPlain.surf = threatData1.surfThreat.data();
	drawPlain.amph = threatData1.amphThreat.data();
	drawRaid.surf = threatData1.raidSurf.data();
	drawRaid.amph = threatData1.raidAmph.data();
	drawCloakThreat = threatData1.cloakThreat.data();
	drawShieldArray = threatData1.shield.data();
	drawShieldAmmoArray = threatData1.shieldAmmo.data();
	drawCover = threatData1.cover.data();
	drawDrawn = &threatData1.drawn;

	const Json::Value& slack = quota["slack_mod"];
	slackMod.allMod = slack.get("all", 1.f).asFloat();
	slackMod.staticMod = slack.get("static", 1.f).asFloat();
	const Json::Value& speedSlack = slack["speed"];
	slackMod.speedMod = speedSlack.get((unsigned)0, 1.f).asFloat() * DEFAULT_SLACK / squareSize;
	slackMod.speedModMax = speedSlack.get((unsigned)1, 2).asInt() * DEFAULT_SLACK / squareSize;
	constexpr float allowedRange = 2000.f;
	ammoReach = 0.f;
	// Jumpers: this share of the jump range on top of the weapon range while the jump is ready (SetEnemyUnitRange);
	// behaviour.json per unit "jump_threat" for one type. 0 = off
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const float jumpThreat = std::max(quota.get("jump_threat", 0.5f).asFloat(), 0.f);
	const Json::Value& behaviours = root["behaviour"];
	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		float slack = squareSize - 1 + cdef.GetAoe() / 2 + DEFAULT_SLACK * slackMod.allMod;
		if (cdef.IsMobile()) {
			// TODO: slack should also depend on own unit's path update rate
			slack += THREAT_UPDATE_RATE * cdef.GetSpeed() / FRAMES_PER_SEC;
		} else {
			slack += DEFAULT_SLACK * slackMod.staticMod;
		}
		if (cdef.IsAbleToJump() && !cdef.IsAbleToFly()) {
			const Json::Value& own = behaviours[cdef.GetDef()->GetName()]["jump_threat"];
			cdef.SetJumpReach((own.isNumeric() ? std::max(own.asFloat(), 0.f) : jumpThreat) * cdef.GetJumpRange());
		}
		// Squares out to its weapon range + slack (0: it can't hit that layer, or past maxRange), and the extra squares
		// with a ready jump's reach, added before rounding
		auto setRange = [&](CCircuitDef::RangeType rt, CCircuitDef::ThreatType tt, bool isArmed, float maxRange) {
			const float realRange = cdef.GetMaxRange(rt);
			isArmed = isArmed && (realRange <= maxRange);
			const int range = isArmed ? int(realRange + slack) / squareSize + 1 : 0;
			cdef.SetThreatRange(tt, range);
			cdef.SetJumpThreatExtra(tt, isArmed ? int(realRange + cdef.GetJumpReach() + slack) / squareSize + 1 - range : 0);
		};
		setRange(CCircuitDef::RangeType::AIR, CCircuitDef::ThreatType::AIR, cdef.HasAntiAir(), std::numeric_limits<float>::max());
		setRange(CCircuitDef::RangeType::LAND, CCircuitDef::ThreatType::LAND, cdef.HasAntiLand(), allowedRange);
		setRange(CCircuitDef::RangeType::WATER, CCircuitDef::ThreatType::WATER, cdef.HasAntiWater(), allowedRange);

		cdef.SetThreatRange(CCircuitDef::ThreatType::CLOAK, GetCloakRange(&cdef));
		cdef.SetThreatRange(CCircuitDef::ThreatType::SHIELD, GetShieldRange(&cdef));
		if (cdef.GetShieldDrain() > 0.f) {
			ammoReach = std::max(ammoReach, cdef.GetShieldRadius());
		}
	}
}

CThreatMap::~CThreatMap()
{
#ifdef DEBUG_VIS
	CCircuitAI* circuit = manager->GetCircuit();
	for (const std::pair<Uint32, float*>& win : sdlWindows) {
		circuit->GetDebugDrawer()->DelSDLWindow(win.first);
		delete[] win.second;
	}
#endif
}

void CThreatMap::EnqueueUpdate()
{
//	if (isUpdating) {
//		return;
//	}
	isUpdating = true;

	CCircuitAI* circuit = manager->GetCircuit();
	areaData = circuit->GetTerrainManager()->GetAreaData();
	drawFrame = circuit->GetLastFrame();
	enqueueTime = std::chrono::steady_clock::now();

	circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>(&CThreatMap::Update, this),
											 std::make_shared<CGameTask>(&CThreatMap::Apply, this));
}

void CThreatMap::SetEnemyUnitRange(CEnemyUnit* e) const
{
	const CCircuitDef* edef = e->GetCircuitDef();
	assert(edef != nullptr);

	// FIXME: DEBUG  comm's threat value is not based on proper weapons
	if (edef->IsRoleComm() && !e->IsFake()) {
		// The fitted weapons' (x comm_range_mult), read once (CEnemyUnit::GetCommWeapons); 0 while unread
		const CCircuitDef::SCommWeapons* cw = e->GetCommWeapons(manager->GetCircuit());
		float maxRange = (cw != nullptr) ? cw->reach : 0.f;
		const float maxAoe = (cw != nullptr) ? cw->reachAoe : 0.f;
		if ((maxRange > 0.f) && e->IsJumpReady()) {
			maxRange += edef->GetJumpReach();  // as below (0 for non-jumpers)
		}
		const float slack = squareSize - 1 + maxAoe / 2
				+ DEFAULT_SLACK * slackMod.allMod
				+ THREAT_UPDATE_RATE * edef->GetSpeed() / FRAMES_PER_SEC;
		const float range = int(maxRange + slack) / squareSize + 1;
		e->SetRange(CCircuitDef::ThreatType::AIR, range);
		e->SetRange(CCircuitDef::ThreatType::LAND, range);
		e->SetRange(CCircuitDef::ThreatType::WATER, range);
		e->SetRange(CCircuitDef::ThreatType::CLOAK, edef->GetThreatRange(CCircuitDef::ThreatType::CLOAK));
		e->SetRange(CCircuitDef::ThreatType::SHIELD, edef->GetThreatRange(CCircuitDef::ThreatType::SHIELD));
	} else {
	// FIXME: DEBUG

		// A jumper whose jump is ready (CEnemyUnit::UpdateJump) reaches farther: quota.jump_threat of its jump range
		// (no extra squares for others)
		const bool isJumpReach = e->IsJumpReady();
		for (CCircuitDef::ThreatT tt = 0; tt < static_cast<CCircuitDef::ThreatT>(CCircuitDef::ThreatType::_SIZE_); ++tt) {
			CCircuitDef::ThreatType type = static_cast<CCircuitDef::ThreatType>(tt);
			e->SetRange(type, edef->GetThreatRange(type) + (isJumpReach ? edef->GetJumpThreatExtra(type) : 0));
		}
	}
}

void CThreatMap::NewEnemy(CEnemyUnit* e) const
{
	e->SetThreat(e->GetDamage());  // TODO: Randomize
	e->SetRange(CCircuitDef::ThreatType::AIR, rangeDefault);
	e->SetRange(CCircuitDef::ThreatType::LAND, rangeDefault);
	e->SetRange(CCircuitDef::ThreatType::WATER, rangeDefault);
	e->SetRange(CCircuitDef::ThreatType::CLOAK, distCloak);
//	e->SetRange(CCircuitDef::ThreatType::SHIELD, 0);
}

float CThreatMap::GetAllThreatAt(const AIFloat3& position) const
{
	const int index = PosToIndex(position);
//	float air = airThreat[index] - THREAT_BASE;
	float land = surfThreat[index] - THREAT_BASE;
//	float water = amphThreat[index] - THREAT_BASE;
	return /*air + */land/* + water*/;
}

bool CThreatMap::IsRaidView(const CCircuitUnit* unit)
{
	const IUnitTask* task = unit->GetTask();
	return (task != nullptr) && task->IsRaidView();
}

void CThreatMap::SetThreatType(CCircuitUnit* unit)
{
	assert(unit != nullptr);
	threatArray = GetLayer(unit, false, false);  // plain view: MetalManager, CanReachAtSafe etc read it unset
}

float CThreatMap::GetThreatAt(const AIFloat3& position) const
{
	return threatArray[PosToIndex(position)] - THREAT_BASE;
}

float CThreatMap::GetThreatAt(CCircuitUnit* unit, const AIFloat3& position) const
{
	return GetLayer(unit, false)[PosToIndex(position)] - THREAT_BASE;
}

float CThreatMap::GetEnemyThreatAt(CCircuitUnit* unit, CEnemyInfo* enemy, const AIFloat3& position) const
{
	// As AddEnemyUnit: ranges in squares + speed slack; air flat, ground with AddEnemyAmphGradient's fall-off
	// (AddEnemyAmphConst for always-hit weapons). Unknown types (radar blips) aren't worth it: 0
	CCircuitDef* edef = enemy->GetCircuitDef();
	if (edef == nullptr) {
		return 0.f;
	}
	const CEnemyUnit* e = enemy->GetData();
	const int vsl = std::min(int(e->GetGroundSpeed() * slackMod.speedMod), slackMod.speedModMax);
	int ex, ez, x, z;
	PosToXZ(e->GetFightPos(), ex, ez);  // where AddEnemyUnit draws it: a jumper's landing spot
	PosToXZ(position, x, z);
	const int sum = SQUARE(ex - x) + SQUARE(ez - z);
	const float threat = e->GetThreat();
	if (unit->GetCircuitDef()->IsAbleToFly()) {
		return (edef->HasAntiAir() && (sum <= SQUARE(e->GetRange(CCircuitDef::ThreatType::AIR) + vsl))) ? threat : 0.f;
	}
	if (!edef->HasAntiLand() && !edef->HasAntiWater()) {
		return 0.f;
	}
	const int range = std::max(e->GetRange(CCircuitDef::ThreatType::LAND), e->GetRange(CCircuitDef::ThreatType::WATER)) + vsl;
	if ((range <= 0) || (sum > SQUARE(range))) {
		return 0.f;
	}
	return edef->IsAlwaysHit() ? threat : threat * (1.0f - 0.5f * sqrtf(sum) / range);
}

float CThreatMap::GetDrawnThreatAt(CCircuitUnit* unit, ICoreUnit::Id enemyId, const AIFloat3& position) const
{
	// As AddEnemyAir, AddEnemyAmphConst and AddEnemyAmphGradient drew it, cell by cell, so that taking it off never
	// takes off more than it added there (which would hide another enemy's threat)
	const SDrawnEnemy* d = GetDrawnEnemy(enemyId);
	if (d == nullptr) {
		return 0.f;
	}
	int ex, ez, x, z;
	PosToXZ(d->pos, ex, ez);
	PosToXZ(position, x, z);
	const int sum = SQUARE(ex - x) + SQUARE(ez - z);
	// The draw's box leaves out the cells range away along an axis (posx - range + 1 .. posx + range - 1)
	auto isInBox = [ex, ez, x, z](int range) { return (std::abs(x - ex) < range) && (std::abs(z - ez) < range); };
	if (unit->GetCircuitDef()->IsAbleToFly()) {
		const int range = d->rangeAir;
		return ((range > 0) && (sum <= SQUARE(range)) && isInBox(range))
				? d->threat * (1.0f - 0.5f * sqrtf(sum) / range) : 0.f;
	}
	const int range = std::max(d->rangeLand, d->rangeWater);
	if ((range <= 0) || (sum > SQUARE(range)) || !isInBox(range)) {
		return 0.f;
	}
	const int index = z * width + x;
	const STerrainMapSector& sector = areaData->sector[index];
	const bool isWaterThreat = (sum <= SQUARE(d->rangeWater)) && sector.isWater;
	const bool isDrawn = unit->GetCircuitDef()->IsAmphibious()
			? (isWaterThreat || ((sum <= SQUARE(d->rangeLand)) && (sector.position.y >= -SQUARE_SIZE * 5)))
			: (isWaterThreat || (sum <= SQUARE(d->rangeLand)));
	if (!isDrawn) {
		return 0.f;
	}
	const float threat = d->threat * (IsRaidView(unit) ? d->raidMod : 1.f);
	return d->isAlwaysHit ? threat : threat * (1.0f - 0.5f * sqrtf(sum) / range);
}

float CThreatMap::GetPlainThreatAt(CCircuitUnit* unit, const AIFloat3& position) const
{
	return GetLayer(unit, false, false)[PosToIndex(position)] - THREAT_BASE;
}

float CThreatMap::GetSquadThreatAt(CCircuitUnit* unit, const AIFloat3& position) const
{
	return GetLayer(unit, true)[PosToIndex(position)] - THREAT_BASE;
}

float CThreatMap::GetSquadThreatExcl(CCircuitUnit* unit, const AIFloat3& position, float exclThreat) const
{
	const int index = PosToIndex(position);
	const float threat = GetLayer(unit, false)[index] - THREAT_BASE;
	if (threat <= exclThreat) {
		return 0.f;  // nothing else there (also: no threat at all)
	}
	// The squad layer is threat x (1 + k x count): take the enemy's threat off and keep the count's factor
	// (the enemy stays in the count: at most k too much)
	const float rest = threat - exclThreat;
	return isCounting ? rest * (GetLayer(unit, true)[index] - THREAT_BASE) / threat : rest;
}

float* CThreatMap::GetLayer(CCircuitUnit* unit, bool isSquad, bool isRaidView) const
{
	assert(unit != nullptr);
	CCircuitDef* cdef = unit->GetCircuitDef();
	if (cdef->IsAbleToFly()) {
		return GetAirLayer(isSquad);
	}
//	if (unit->GetPos(circuit->GetLastFrame()).y < -SQUARE_SIZE * 5) {
	if (cdef->IsAmphibious()) {
		return GetAmphLayer(isRaidView, isSquad);
	}
	return GetSurfLayer(isRaidView, isSquad);
}

float CThreatMap::GetUnitThreat(CCircuitUnit* unit) const
{
	float health = unit->GetUnit()->GetHealth() + unit->GetShieldPower() * SHIELD_MOD;
	return unit->GetDamage() * sqrtf(std::max(health, 0.f));  // / unit->GetUnit()->GetMaxHealth();
}

inline void CThreatMap::PosToXZ(const AIFloat3& pos, int& x, int& z) const
{
	x = (int)pos.x / squareSize;
	z = (int)pos.z / squareSize;
}

inline int CThreatMap::PosToIndex(const AIFloat3& pos) const
{
	assert((pos.x >= 0) && (pos.x < CTerrainManager::GetTerrainWidth()) &&
		   (pos.z >= 0) && (pos.z < CTerrainManager::GetTerrainHeight()));
	int x, z;
	PosToXZ(pos, x, z);
	return z * width + x;
}

inline AIFloat3 CThreatMap::XZToPos(int x, int z) const
{
	AIFloat3 pos;
	pos.z = z * squareSize + squareSize / 2;
	pos.x = x * squareSize + squareSize / 2;
	return pos;
}

void CThreatMap::AddEnemyUnit(const SEnemyData& e)
{
	CCircuitDef* cdef = e.cdef;
	if (cdef == nullptr) {
		AddEnemyUnitAll(e);
		return;
	}

	const int vsl = std::min(int(e.GetGroundSpeed() * slackMod.speedMod), slackMod.speedModMax);
	const float count = isCounting ? e.GetCountWeight() : 0.f;
	// GetDrawnThreatAt: what is drawn below, for one enemy
	SDrawnEnemy drawn{e.GetFightPos(), 0, 0, 0, e.threat, 1.f, cdef->IsAlwaysHit()};
	if (cdef->HasAntiAir()) {
		AddEnemyAir(e, vsl, count);
		drawn.rangeAir = e.GetRange(CCircuitDef::ThreatType::AIR) + vsl;
	}
	if (cdef->HasAntiLand() || cdef->HasAntiWater()) {
		auto addAmph = cdef->IsAlwaysHit() ? &CThreatMap::AddEnemyAmphConst : &CThreatMap::AddEnemyAmphGradient;
		(this->*addAmph)(e, vsl, e.threat, count, drawPlain);
		// Raid view: only a type with a raid multiplier is drawn again, as the difference it makes
		// (threat x (raid_thr_mod - 1), count weight raid - plain); FinishLayers adds the plain layers to it.
		// Its sole long-reload weapon reloading (quota.reload_threat_min, CEnemyUnit::UpdateReload) and not ready
		// before this map is next drawn: neither threat nor count there (fast units can use the gap; builders and
		// slow groups, on the plain view, can't get in and out before the next shot)
		const bool isReloadFree = e.IsReloadFree(drawFrame) && e.IsReloadFree(drawFrame + THREAT_UPDATE_RATE);
		const float raidMod = isReloadFree ? 0.f : cdef->GetRaidThrMod();
		if ((raidMod != 1.f) && (e.threat > 0.f)) {
			const float raidCount = isCounting ? (isReloadFree ? 0.f : e.GetRaidCountWeight()) - count : 0.f;
			(this->*addAmph)(e, vsl, e.threat * (raidMod - 1.f), raidCount, drawRaid);
			++raidModCount;
		}
		drawn.rangeLand = e.GetRange(CCircuitDef::ThreatType::LAND) + vsl;
		drawn.rangeWater = e.GetRange(CCircuitDef::ThreatType::WATER) + vsl;
		drawn.raidMod = ((raidMod != 1.f) && (e.threat > 0.f)) ? raidMod : 1.f;
	}
	if (!e.IsFake() && ((drawn.rangeAir > 0) || (drawn.rangeLand > 0) || (drawn.rangeWater > 0))) {
		(*drawDrawn)[e.id] = drawn;
	}
	AddDecloaker(e);
	// Shields: AddShields, once all enemies are known
}

void CThreatMap::AddEnemyUnitAll(const SEnemyData& e)
{
	// Unknown type (radar blip): might be a constructor or eco unit, so it adds no unit count. No raid multiplier
	// either: the raid view gets it as the plain view does
	AddEnemyAir(e);
	AddEnemyAmphGradient(e, 0, e.threat, 0.f, drawPlain);
	AddDecloaker(e);
}

void CThreatMap::AddEnemyAir(const SEnemyData& e, const int slack, const float count)
{
	int posx, posz;
	PosToXZ(e.GetFightPos(), posx, posz);  // a jumper in flight: where it lands

	const float threat = e.threat/* - THREAT_DECAY*/;
	const int range = e.GetRange(CCircuitDef::ThreatType::AIR) + slack;
	const int rangeSq = SQUARE(range);

	// Threat circles are large and often have appendix, decrease it by 1 for micro-optimization
	const int beginX = std::max(int(posx - range + 1),      0);
	const int endX   = std::min(int(posx + range    ),  width);
	const int beginZ = std::max(int(posz - range + 1),      0);
	const int endZ   = std::min(int(posz + range    ), height);

	for (int z = beginZ; z < endZ; ++z) {
		const int dzSq = SQUARE(posz - z);
		for (int x = beginX; x < endX; ++x) {
			const int dxSq = SQUARE(posx - x);
			const int sum = dxSq + dzSq;
			if (sum > rangeSq) {
				continue;
			}

			const int index = z * width + x;
			const float heat = threat * (1.0f - 0.5f * sqrtf(sum) / range);
			// MicroPather cannot deal with negative costs
			// (which may arise due to floating-point drift)
			// nor with zero-cost nodes (see MP::SetMapData,
			// threat is not used as an additive overlay)
			drawAirThreat[index] += heat;
			if (count > 0.f) {
				drawAirSquad[index] += count;
			}
		}
	}
}

void CThreatMap::AddEnemyAmphConst(const SEnemyData& e, const int slack, const float threat, const float count,
		const SDrawLayers& layers)
{
	int posx, posz;
	PosToXZ(e.GetFightPos(), posx, posz);  // a jumper in flight: where it lands

	float* drawSurf = layers.surf;
	float* drawAmph = layers.amph;
	float* drawSurfCount = layers.surfSquad;
	float* drawAmphCount = layers.amphSquad;
	const bool isCount = (count != 0.f);  // squad layers only while isCounting: count is 0 otherwise
	const int rangeLand = e.GetRange(CCircuitDef::ThreatType::LAND) + slack;
	const int rangeLandSq = SQUARE(rangeLand);
	const int rangeWater = e.GetRange(CCircuitDef::ThreatType::WATER) + slack;
	const int rangeWaterSq = SQUARE(rangeWater);
	const int range = std::max(rangeLand, rangeWater);
	const std::vector<STerrainMapSector>& sector = areaData->sector;

	const int beginX = std::max(int(posx - range + 1),      0);
	const int endX   = std::min(int(posx + range    ),  width);
	const int beginZ = std::max(int(posz - range + 1),      0);
	const int endZ   = std::min(int(posz + range    ), height);

	for (int z = beginZ; z < endZ; ++z) {
		const int dzSq = SQUARE(posz - z);
		for (int x = beginX; x < endX; ++x) {
			const int dxSq = SQUARE(posx - x);

			const int sum = dxSq + dzSq;
			const int index = z * width + x;
			bool isWaterThreat = (sum <= rangeWaterSq) && sector[index].isWater;
			if (isWaterThreat || ((sum <= rangeLandSq) && (sector[index].position.y >= -SQUARE_SIZE * 5)))
			{
				drawAmph[index] += threat;
				if (isCount) {
					drawAmphCount[index] += count;
				}
			}
			if (isWaterThreat || (sum <= rangeLandSq))
			{
				drawSurf[index] += threat;
				if (isCount) {
					drawSurfCount[index] += count;
				}
			}
		}
	}
}

void CThreatMap::AddEnemyAmphGradient(const SEnemyData& e, const int slack, const float threat, const float count,
		const SDrawLayers& layers)
{
	int posx, posz;
	PosToXZ(e.GetFightPos(), posx, posz);  // a jumper in flight: where it lands

	float* drawSurf = layers.surf;
	float* drawAmph = layers.amph;
	float* drawSurfCount = layers.surfSquad;
	float* drawAmphCount = layers.amphSquad;
	const bool isCount = (count != 0.f);  // squad layers only while isCounting: count is 0 otherwise
	const int rangeLand = e.GetRange(CCircuitDef::ThreatType::LAND) + slack;
	const int rangeLandSq = SQUARE(rangeLand);
	const int rangeWater = e.GetRange(CCircuitDef::ThreatType::WATER) + slack;
	const int rangeWaterSq = SQUARE(rangeWater);
	const int range = std::max(rangeLand, rangeWater);
	const std::vector<STerrainMapSector>& sector = areaData->sector;

	const int beginX = std::max(int(posx - range + 1),      0);
	const int endX   = std::min(int(posx + range    ),  width);
	const int beginZ = std::max(int(posz - range + 1),      0);
	const int endZ   = std::min(int(posz + range    ), height);

	for (int z = beginZ; z < endZ; ++z) {
		const int dzSq = SQUARE(posz - z);
		for (int x = beginX; x < endX; ++x) {
			const int dxSq = SQUARE(posx - x);

			// TODO: 1) Draw as LOS. 2) Separate draw rules for artillery, superweapons, instant-hit weapons
			// Arty: center have no/little threat
			// Super: same as arty, or totally ignore its threat
			// Laser: no gradient
			const int sum = dxSq + dzSq;
			const int index = z * width + x;
			const float heat = threat * (1.0f - 0.5f * sqrtf(sum) / range);
			bool isWaterThreat = (sum <= rangeWaterSq) && sector[index].isWater;
			if (isWaterThreat || ((sum <= rangeLandSq) && (sector[index].position.y >= -SQUARE_SIZE * 5)))
			{
				drawAmph[index] += heat;
				if (isCount) {
					drawAmphCount[index] += count;
				}
			}
			if (isWaterThreat || (sum <= rangeLandSq))
			{
				drawSurf[index] += heat;
				if (isCount) {
					drawSurfCount[index] += count;
				}
			}
		}
	}
}

void CThreatMap::AddDecloaker(const SEnemyData& e)
{
	int posx, posz;
	PosToXZ(e.pos, posx, posz);

	const float threatCloak = THREAT_CLOAK;
	const int rangeCloak = e.GetRange(CCircuitDef::ThreatType::CLOAK);
	const int rangeCloakSq = SQUARE(rangeCloak);

	// For small decloak ranges full range shouldn't hit performance
	const int beginX = std::max(int(posx - rangeCloak + 1),      0);
	const int endX   = std::min(int(posx + rangeCloak    ),  width);
	const int beginZ = std::max(int(posz - rangeCloak + 1),      0);
	const int endZ   = std::min(int(posz + rangeCloak    ), height);

	for (int z = beginZ; z < endZ; ++z) {
		const int dzSq = SQUARE(posz - z);
		for (int x = beginX; x < endX; ++x) {
			const int dxSq = SQUARE(posx - x);
			const int sum = dxSq + dzSq;
			if (sum > rangeCloakSq) {
				continue;
			}

			const int index = z * width + x;
			const float heat = threatCloak * (1.0f - 0.75f * sqrtf(sum) / rangeCloak);
			drawCloakThreat[index] += heat;
		}
	}
}

// Allied statics with more land range give no cover: as the threat map leaves out enemy ones (allowedRange)
static constexpr float COVER_MAX_RANGE = 2000.f;

float CThreatMap::GetCoverRange(const CCircuitDef* sdef, float range)
{
	// Its weapon's real reach, not its threat range: that carries the slack for keeping clear of an enemy static
	// (DEFAULT_SLACK, AoE), which as cover would count ground the static can't shoot
	if ((range <= 0.f) || (range > COVER_MAX_RANGE)) {
		return 0.f;
	}
	// Half of it past 1000 elmos, as the influence map counts long-range units (CInfluenceMap::GetUnitRange)
	return (sdef->GetMaxRange() > 1000.f) ? range / 2 : range;
}

void CThreatMap::PrepareCover()
{
	// Values only, never CAllyUnit pointers: the ally list is rebuilt at every influence map apply
	coverSources.clear();
	if (!isCoverOn) {
		return;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	for (auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		CCircuitDef* adef = ally->GetCircuitDef();
		if ((adef == nullptr) || adef->IsMobile() || !adef->IsAttacker()) {
			continue;
		}
		const float range = adef->HasAntiLand() ? GetCoverRange(adef, adef->GetMaxRange(CCircuitDef::RangeType::LAND)) : 0.f;
		if (range <= 0.f) {
			continue;  // anti-air only, or as long-ranged as the threat map leaves out
		}
		const AIFloat3& pos = ally->GetPos(frame);
		if (!utils::is_valid(pos) || ally->GetUnit()->IsParalyzed()) {
			continue;
		}
		const float power = IFighterTask::GetCoverPower(ally);  // 0 for a nanoframe
		if (power <= 0.f) {
			continue;
		}
		const int index = GetClampedIndex(pos);
		coverSources.push_back({index % width, index / width, power, range / squareSize});
	}
}

void CThreatMap::AddCover(SThreatData& threatData)
{
	// Each static's power x CAllyCover::Falloff over its range. Water cells get none (IsWaterCell)
	const std::vector<STerrainMapSector>& sector = areaData->sector;
	for (const SCoverSource& s : coverSources) {
		const float rangeSq = SQUARE(s.range);
		const int reach = static_cast<int>(s.range);  // cells farther along x or z are out of range
		const int beginX = std::max(s.x - reach, 0);
		const int endX   = std::min(s.x + reach + 1, width);
		const int beginZ = std::max(s.z - reach, 0);
		const int endZ   = std::min(s.z + reach + 1, height);
		threatData.coverBox.Add({beginX, beginZ, endX, endZ});
		for (int z = beginZ; z < endZ; ++z) {
			const int dzSq = SQUARE(s.z - z);
			for (int x = beginX; x < endX; ++x) {
				const int sum = SQUARE(s.x - x) + dzSq;
				if (sum >= rangeSq) {
					continue;
				}
				const int index = z * width + x;
				if (sector[index].isWater) {
					continue;
				}
				drawCover[index] += s.power * CAllyCover::Falloff(sum, rangeSq);
			}
		}
	}
}

float CThreatMap::GetDefenceCoverAt(const AIFloat3& position) const
{
	return isCoverOn ? coverArray[GetClampedIndex(position)] : 0.f;
}

bool CThreatMap::IsWaterAt(const AIFloat3& position) const
{
	return IsWaterCell(GetClampedIndex(position));
}

int CThreatMap::GetClampedIndex(const AIFloat3& position) const
{
	const int x = utils::clamp(static_cast<int>(position.x) / squareSize, 0, width - 1);
	const int z = utils::clamp(static_cast<int>(position.z) / squareSize, 0, height - 1);
	return z * width + x;
}

void CThreatMap::AddShields(const std::vector<SEnemyData>& hostiles, const std::vector<SEnemyData>& peaces)
{
	// Each shield's charge is shared by the armed enemies inside it, so that a ball's shields count once in all.
	// Painting the whole charge on every cell it covers counted it again for every unit under it (and a ball of
	// overlapping shields looked several times stronger than it is). Armed: unarmed units (Aspis, cons) add no
	// threat, so a share on them would be lost. A cell is inside when its centre is within the real shield radius
	// (or it is the shield's own cell); the units are counted by the same test, so the shares add up to the charge.
	std::vector<int> armedCells;  // cell of each armed enemy that a shield can cover
	std::vector<int> fedCells;  // of those, the shield-fed ones (Felon)
	armedCells.reserve(hostiles.size());
	for (const SEnemyData& e : hostiles) {
		if ((e.cdef == nullptr) || e.isBeingBuilt || e.IsFake()) {
			continue;
		}
		int x, z;
		PosToXZ(e.pos, x, z);
		if ((x >= 0) && (x < width) && (z >= 0) && (z < height)) {
			armedCells.push_back(z * width + x);
			if (e.cdef->GetShieldDrain() > 0.f) {
				fedCells.push_back(z * width + x);
			}
		}
	}
	if (armedCells.empty()) {
		return;
	}
	for (const std::vector<SEnemyData>* enemies : {&hostiles, &peaces}) {
		for (const SEnemyData& e : *enemies) {
			if ((e.cdef != nullptr) && (e.cdef->GetShieldMount() != nullptr) && !e.isBeingBuilt && !e.IsFake()) {
				AddShield(e, armedCells, fedCells);
			}
		}
	}
}

inline bool CThreatMap::IsCellInRadius(const SEnemyData& e, float sqRadius, int x, int z) const
{
	// Its centre is within the radius, or it is e's own cell
	int posx, posz;
	PosToXZ(e.pos, posx, posz);
	return ((x == posx) && (z == posz)) || (XZToPos(x, z).SqDistance2D(e.pos) <= sqRadius);
}

template<typename F>
void CThreatMap::ForCellsInRadius(const SEnemyData& e, float radius, F&& f) const
{
	int posx, posz;
	PosToXZ(e.pos, posx, posz);
	const float sqRadius = SQUARE(radius);
	const int range = int(radius) / squareSize + 1;
	const int beginX = std::max(int(posx - range + 1),      0);
	const int endX   = std::min(int(posx + range    ),  width);
	const int beginZ = std::max(int(posz - range + 1),      0);
	const int endZ   = std::min(int(posz + range    ), height);
	for (int z = beginZ; z < endZ; ++z) {
		for (int x = beginX; x < endX; ++x) {
			if (IsCellInRadius(e, sqRadius, x, z)) {
				f(z * width + x);
			}
		}
	}
}

int CThreatMap::CountCellsInRadius(const SEnemyData& e, float radius, const std::vector<int>& cells) const
{
	const float sqRadius = SQUARE(radius);
	int count = 0;
	for (int index : cells) {
		if (IsCellInRadius(e, sqRadius, index % width, index / width)) {
			++count;
		}
	}
	return count;
}

void CThreatMap::AddShield(const SEnemyData& e, const std::vector<int>& armedCells, const std::vector<int>& fedCells)
{
	if (e.shieldPower <= 0.f) {
		return;
	}
	if (!fedCells.empty() && e.cdef->IsShieldLinked()) {
		AddShieldAmmo(e, fedCells);
	}

	const float radius = e.cdef->GetShieldRadius();
	const int count = CountCellsInRadius(e, radius, armedCells);
	if (count == 0) {
		return;  // shields no armed enemy
	}
	const float shieldVal = e.shieldPower / count;
	ForCellsInRadius(e, radius, [this, shieldVal](int index) {
		drawShieldArray[index] += shieldVal;
	});
}

void CThreatMap::AddShieldAmmo(const SEnemyData& e, const std::vector<int>& fedCells)
{
	// Zero-K's shield link moves charge between touching shields (centres within the sum of their radii), so a
	// Felon fires from the linked ones too. Its charge is shared by the shield-fed enemies it touches, so that
	// two Felons in one ball don't both count it all
	const float reach = e.cdef->GetShieldRadius() + ammoReach;
	const int count = CountCellsInRadius(e, reach, fedCells);
	if (count == 0) {
		return;
	}
	const float ammoVal = e.shieldPower / count;
	ForCellsInRadius(e, reach, [this, ammoVal](int index) {
		drawShieldAmmoArray[index] += ammoVal;
	});
}

int CThreatMap::GetCloakRange(const CCircuitDef* edef) const
{
	const int sizeX = edef->GetDef()->GetXSize() * (SQUARE_SIZE / 2);
	const int sizeZ = edef->GetDef()->GetZSize() * (SQUARE_SIZE / 2);
	int threatRange = distCloak;
	if (edef->IsMobile()) {
		threatRange += (DEFAULT_SLACK * 2) / squareSize;
	}
	return (int)sqrtf(SQUARE(sizeX) + SQUARE(sizeZ)) / squareSize + threatRange;
}

int CThreatMap::GetShieldRange(const CCircuitDef* edef) const
{
	return (edef->GetShieldMount() != nullptr) ? (int)edef->GetShieldRadius() / squareSize + 1 : 0;
}

float CThreatMap::GetEnemyUnitThreat(const CEnemyUnit* e) const
{
	if (e->IsBeingBuilt()) {
		return .0f;  // THREAT_BASE;
	}
	const float health = e->GetHealth();
	if (health <= .0f) {
		return .0f;
	}
	// Its share of the shields over its cell (AddShields), its own shield included
	int x, z;
	PosToXZ(e->GetPos(), x, z);
	const int index = z * width + x;
	return e->GetDamage() * GetOwnShieldMod(e, index)
			* sqrtf(health + shieldArray[index] * SHIELD_MOD);  // / unit->GetUnit()->GetMaxHealth();
}

float CThreatMap::GetOwnShieldMod(const CEnemyUnit* e, int index) const
{
	// A unit with its own shield fights worse as it drains: it's easily destroyed (quota.shield_empty_threat at
	// empty; area shields over it count in its health instead). 1 at full, as def threat is
	const CCircuitDef* edef = e->GetCircuitDef();
	if ((edef == nullptr) || (edef->GetMaxShield() <= 0.f)) {
		return 1.f;
	}
	const float drain = edef->GetShieldDrain();
	// Shield-fed weapon (Felon): the charge it can draw on, its own and its share of the linked shields'
	// (AddShieldAmmo), which also refill its own, so a Felon firing in a full ball doesn't read as drained.
	// At least its own: the cell may be from before it moved
	const float charge = (drain > 0.f) ? std::max(shieldAmmoArray[index], e->GetShieldPower()) : e->GetShieldPower();
	const float fill = utils::clamp(charge / edef->GetMaxShield(), 0.f, 1.f);
	float mod = emptyShieldMod + (1.f - emptyShieldMod) * fill;
	if (drain > 0.f) {
		// The share of its full fire rate that charge and its regen keep up over quota.shield_ammo_time, against a
		// lone Felon's at full charge (def threat). sqrt: threat goes as sqrt(dps). Empty: what the regen feeds; with
		// full linked shields more than 1, up to sqrt(1 / a lone full Felon's share)
		auto fireShare = [this, edef, drain](float ammo) {
			return std::min((ammo / ammoTime + edef->GetShieldRegen()) / drain, 1.f);
		};
		mod *= sqrtf(fireShare(charge) / fireShare(edef->GetMaxShield()));
	}
	return mod;
}

void CThreatMap::Prepare(SThreatData& threatData)
{
	std::fill(threatData.airThreat.begin(), threatData.airThreat.end(), THREAT_BASE);
	std::fill(threatData.surfThreat.begin(), threatData.surfThreat.end(), THREAT_BASE);
	std::fill(threatData.amphThreat.begin(), threatData.amphThreat.end(), THREAT_BASE);
	std::fill(threatData.cloakThreat.begin(), threatData.cloakThreat.end(), THREAT_BASE);
	std::fill(threatData.shield.begin(), threatData.shield.end(), 0.f);
	std::fill(threatData.shieldAmmo.begin(), threatData.shieldAmmo.end(), 0.f);
	// Raid layers hold differences while drawing (FinishLayers): 0, not THREAT_BASE
	std::fill(threatData.raidSurf.begin(), threatData.raidSurf.end(), 0.f);
	std::fill(threatData.raidAmph.begin(), threatData.raidAmph.end(), 0.f);

	drawAirThreat = threatData.airThreat.data();
	drawPlain.surf = threatData.surfThreat.data();
	drawPlain.amph = threatData.amphThreat.data();
	drawRaid.surf = threatData.raidSurf.data();
	drawRaid.amph = threatData.raidAmph.data();
	drawCloakThreat = threatData.cloakThreat.data();
	drawShieldArray = threatData.shield.data();
	drawShieldAmmoArray = threatData.shieldAmmo.data();
	if (isCoverOn) {
		std::fill(threatData.cover.begin(), threatData.cover.end(), 0.f);
	}
	drawCover = threatData.cover.data();
	threatData.coverBox = {width, height, 0, 0};  // empty; AddCover widens it
	threatData.drawn.clear();
	drawDrawn = &threatData.drawn;

	if (isCounting) {
		std::fill(threatData.airSquad.begin(), threatData.airSquad.end(), 0.f);
		std::fill(threatData.surfSquad.begin(), threatData.surfSquad.end(), 0.f);
		std::fill(threatData.amphSquad.begin(), threatData.amphSquad.end(), 0.f);
		std::fill(threatData.raidSurfSquad.begin(), threatData.raidSurfSquad.end(), 0.f);
		std::fill(threatData.raidAmphSquad.begin(), threatData.raidAmphSquad.end(), 0.f);
		drawAirSquad = threatData.airSquad.data();
		drawPlain.surfSquad = threatData.surfSquad.data();
		drawPlain.amphSquad = threatData.amphSquad.data();
		drawRaid.surfSquad = threatData.raidSurfSquad.data();
		drawRaid.amphSquad = threatData.raidAmphSquad.data();
	}
}

void CThreatMap::FinishLayers(SThreatData& threatData)
{
	// Squad layers held the enemy unit count: squad threat = threat x CountMod(count).
	// Raid layers held the difference the enemies with a raid multiplier make, their squad layers the difference in
	// the count: raid = plain + difference (at least THREAT_BASE: float drift), raid squad = raid x CountMod(count +
	// count difference). Every multiplier at 1: the differences are all 0, and the raid layers equal the plain ones
	// bit for bit (x + 0.f is x, and the squad formula is the same expression)
	float maxCnt = 0.f;
	auto countOnly = [this, &maxCnt](const FloatVec& threat, FloatVec& squad) {
		for (size_t i = 0; i < squad.size(); ++i) {
			const float count = squad[i];
			maxCnt = std::max(maxCnt, count);
			squad[i] = THREAT_BASE + (threat[i] - THREAT_BASE) * GetCountMod(count);
		}
	};
	auto withRaid = [this, &maxCnt](const FloatVec& threat, FloatVec& squad, FloatVec& raid, FloatVec& raidSquad) {
		for (size_t i = 0; i < raid.size(); ++i) {
			const float count = squad[i];  // read before it turns into squad threat
			maxCnt = std::max(maxCnt, count);
			squad[i] = THREAT_BASE + (threat[i] - THREAT_BASE) * GetCountMod(count);
			raid[i] = std::max(threat[i] + raid[i], THREAT_BASE);
			raidSquad[i] = THREAT_BASE + (raid[i] - THREAT_BASE) * GetCountMod(std::max(count + raidSquad[i], 0.f));
		}
	};
	auto raidOnly = [](const FloatVec& threat, FloatVec& raid) {
		for (size_t i = 0; i < raid.size(); ++i) {
			raid[i] = std::max(threat[i] + raid[i], THREAT_BASE);
		}
	};
	if (isCounting) {
		countOnly(threatData.airThreat, threatData.airSquad);
		withRaid(threatData.surfThreat, threatData.surfSquad, threatData.raidSurf, threatData.raidSurfSquad);
		withRaid(threatData.amphThreat, threatData.amphSquad, threatData.raidAmph, threatData.raidAmphSquad);
		maxCount = maxCnt;
	} else {
		raidOnly(threatData.surfThreat, threatData.raidSurf);
		raidOnly(threatData.amphThreat, threatData.raidAmph);
	}
}

void CThreatMap::Update()
{
	const auto startTime = std::chrono::steady_clock::now();
	const float waitMs = std::chrono::duration<float, std::milli>(startTime - enqueueTime).count();
	waitMsSum += waitMs;
	waitMsMax = std::max(waitMsMax, waitMs);
	Prepare(*GetNextThreatData());
	raidModCount = 0;

	CEnemyManager* enemyMgr = manager->GetCircuit()->GetEnemyManager();

	for (const SEnemyData& e : enemyMgr->GetHostileDatas()) {
		AddEnemyUnit(e);
	}
	hostileCount = enemyMgr->GetHostileDatas().size();

	for (const SEnemyData& e : enemyMgr->GetPeaceDatas()) {
		AddDecloaker(e);
	}

	AddShields(enemyMgr->GetHostileDatas(), enemyMgr->GetPeaceDatas());

	FinishLayers(*GetNextThreatData());

	if (isCoverOn) {
		AddCover(*GetNextThreatData());
	}

	const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - startTime).count();
	updateMsSum += ms;
	updateMsMax = std::max(updateMsMax, ms);
	++updateNum;
}

void CThreatMap::Apply()
{
	SwapBuffers();
	isUpdating = false;

	const int frame = manager->GetCircuit()->GetLastFrame();
	if (frame >= countLogFrame + FRAMES_PER_SEC * 60) {
		countLogFrame = frame;
		LogStats();
	}

#ifdef DEBUG_VIS
	UpdateVis();
#endif
}

void CThreatMap::LogStats()
{
	// For tuning quota.group_count_power and raid_thr_mod, once a minute
	CCircuitAI* circuit = manager->GetCircuit();
	if (isCounting) {
		circuit->DLOG("THREAT count: up to %.1f enemies can fire at one cell: squad threat up to x%.2f",
				maxCount, GetCountMod(maxCount));
	}
	// The cell where the raid view differs most from the plain one (the read layers: the update just applied)
	int gapIdx = -1;
	float maxGap = 0.f;
	for (int i = 0; i < mapSize; ++i) {
		const float gap = std::fabs(raidSurf[i] - surfThreat[i]);
		if (gap > maxGap) {
			maxGap = gap;
			gapIdx = i;
		}
	}
	const float avgMs = (updateNum > 0) ? updateMsSum / updateNum : 0.f;
	const float avgWaitMs = (updateNum > 0) ? waitMsSum / updateNum : 0.f;
	if (gapIdx >= 0) {
		const AIFloat3 gapPos = XZToPos(gapIdx % width, gapIdx / width);
		circuit->DLOG("THREAT raid view: %i of %i enemies have a raid multiplier; biggest gap at (%.0f, %.0f):"
				" surface %.2f, raid %.2f | update %.2f ms avg, %.2f ms max (%i updates); queue wait %.2f ms avg,"
				" %.2f ms max", raidModCount, hostileCount, gapPos.x, gapPos.z, surfThreat[gapIdx] - THREAT_BASE,
				raidSurf[gapIdx] - THREAT_BASE, avgMs, updateMsMax, updateNum, avgWaitMs, waitMsMax);
	} else {
		circuit->DLOG("THREAT raid view: %i of %i enemies have a raid multiplier; same as surface"
				" | update %.2f ms avg, %.2f ms max (%i updates); queue wait %.2f ms avg, %.2f ms max",
				raidModCount, hostileCount, avgMs, updateMsMax, updateNum, avgWaitMs, waitMsMax);
	}
	updateMsSum = 0.f;
	updateMsMax = 0.f;
	updateNum = 0;
	waitMsSum = 0.f;
	waitMsMax = 0.f;
}

void CThreatMap::SwapBuffers()
{
	pThreatData = GetNextThreatData();
	SetReadPointers(*pThreatData.load());
}

void CThreatMap::SetReadPointers(SThreatData& threatData)
{
	airThreat = threatData.airThreat.data();
	surfThreat = threatData.surfThreat.data();
	amphThreat = threatData.amphThreat.data();
	cloakThreat = threatData.cloakThreat.data();
	shieldArray = threatData.shield.data();
	shieldAmmoArray = threatData.shieldAmmo.data();
	// Not counting: the squad layers are the threat layers (squad threat = threat). Read only: the draw pointers
	// never alias them (Prepare), or drawing the count would add into the threat
	airSquad = isCounting ? threatData.airSquad.data() : airThreat;
	surfSquad = isCounting ? threatData.surfSquad.data() : surfThreat;
	amphSquad = isCounting ? threatData.amphSquad.data() : amphThreat;
	raidSurf = threatData.raidSurf.data();
	raidAmph = threatData.raidAmph.data();
	raidSurfSquad = isCounting ? threatData.raidSurfSquad.data() : raidSurf;
	raidAmphSquad = isCounting ? threatData.raidAmphSquad.data() : raidAmph;
	coverArray = threatData.cover.data();
	coverBox = threatData.coverBox;
	drawnRead = &threatData.drawn;
	threatArray = surfThreat;
}

#ifdef DEBUG_VIS
void CThreatMap::UpdateVis()
{
	CCircuitAI* circuit = manager->GetCircuit();
	if (isWidgetDrawing || isWidgetPrinting) {
		std::ostringstream cmd;
		cmd << "ai_thr_data:";
		for (int i = 0; i < mapSize; ++i) {
			cmd << surfThreat[i] << " ";
		}
		std::string s = cmd.str();
		circuit->GetLua()->CallRules(s.c_str(), s.size());
	}

	if (sdlWindows.empty()/* || (currMaxThreat < .1f)*/) {
		return;
	}

	Uint32 sdlWindowId;
	float* dbgMap;
	std::tie(sdlWindowId, dbgMap) = sdlWindows[0];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((airThreat[i] - THREAT_BASE) / 40.0f /*currMaxThreat*/, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);

	std::tie(sdlWindowId, dbgMap) = sdlWindows[1];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((surfThreat[i] - THREAT_BASE) / 40.0f, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);

	std::tie(sdlWindowId, dbgMap) = sdlWindows[2];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((amphThreat[i] - THREAT_BASE) / 40.0f, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);

	std::tie(sdlWindowId, dbgMap) = sdlWindows[3];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((cloakThreat[i] - THREAT_BASE) / THREAT_CLOAK, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);

	std::tie(sdlWindowId, dbgMap) = sdlWindows[4];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((surfSquad[i] - THREAT_BASE) / 40.0f, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);

	std::tie(sdlWindowId, dbgMap) = sdlWindows[5];
	for (int i = 0; i < mapSize; ++i) {
		dbgMap[i] = std::min<float>((raidSurf[i] - THREAT_BASE) / 40.0f, 1.0f);
	}
	circuit->GetDebugDrawer()->DrawMap(sdlWindowId, dbgMap);
}

void CThreatMap::ToggleSDLVis()
{
	CCircuitAI* circuit = manager->GetCircuit();
	if (sdlWindows.empty()) {
		// ~threat
		std::pair<Uint32, float*> win;
		std::string label;

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: AIR Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: SURFACE Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: AMPHIBIOUS Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: CLOAK Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: SURFACE SQUAD Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		win.second = new float [mapSize];
		label = utils::int_to_string(circuit->GetSkirmishAIId(), "Circuit AI [%i] :: SURFACE RAID Threat Map");
		win.first = circuit->GetDebugDrawer()->AddSDLWindow(width, height, label.c_str());
		sdlWindows.push_back(win);

		UpdateVis();
	} else {
		for (const std::pair<Uint32, float*>& win : sdlWindows) {
			circuit->GetDebugDrawer()->DelSDLWindow(win.first);
			delete[] win.second;
		}
		sdlWindows.clear();
	}
}

void CThreatMap::ToggleWidgetDraw()
{
	CCircuitAI* circuit = manager->GetCircuit();
	std::string cmd("ai_thr_draw:");
	std::string result = circuit->GetLua()->CallRules(cmd.c_str(), cmd.size());

	isWidgetDrawing = (result == "1");
	if (isWidgetDrawing) {
		cmd = utils::int_to_string(squareSize, "ai_thr_size:%i");
		cmd += utils::float_to_string(THREAT_BASE, " %f");
		circuit->GetLua()->CallRules(cmd.c_str(), cmd.size());

		UpdateVis();
	}
}

void CThreatMap::ToggleWidgetPrint()
{
	CCircuitAI* circuit = manager->GetCircuit();
	std::string cmd("ai_thr_print:");
	std::string result = circuit->GetLua()->CallRules(cmd.c_str(), cmd.size());

	isWidgetPrinting = (result == "1");
	if (isWidgetPrinting) {
		cmd = utils::int_to_string(squareSize, "ai_thr_size:%i");
		cmd += utils::float_to_string(THREAT_BASE, " %f");
		circuit->GetLua()->CallRules(cmd.c_str(), cmd.size());

		UpdateVis();
	}
}

void CThreatMap::SetMaxThreat(float maxThreat)
{
	CCircuitAI* circuit = manager->GetCircuit();
	std::string cmd = utils::float_to_string(maxThreat, "ai_thr_div:%f");
	circuit->GetLua()->CallRules(cmd.c_str(), cmd.size());
}
#endif

} // namespace circuit
