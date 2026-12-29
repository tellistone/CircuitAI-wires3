/*
 * EnemyManager.cpp
 *
 *  Created on: Dec 25, 2019
 *      Author: rlcevg
 */

#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "map/MapManager.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"

#include "Log.h"
#include "json/json.h"
#include "util/Utils.h"

#include "spring/SpringCallback.h"

#include "WrappUnit.h"
#include "Cheats.h"

#include <algorithm>
#include <map>
#include <cmath>
#include <limits>

namespace circuit {

using namespace springai;

CEnemyManager::CEnemyManager(CCircuitAI* circuit)
		: circuit(circuit)
		, enemyIterator(0)
		, pGroupData(&groupData0)
		, enemyGroups(groupData0.enemyGroups)
		, maxThreatGroupIdx(0)
		, isUpdating(false)
		, enemyMobileCost(0.f)
		, mobileThreat(0.f)
		, staticThreat(0.f)
		, isAreaUpdated(true)
{
	enemyInfos.fill({0.f, 0.f});

	enemyPos = AIFloat3(circuit->GetTerrainManager()->GetTerrainWidth() / 2, 0, circuit->GetTerrainManager()->GetTerrainHeight() / 2);
	enemyGroups.push_back(SEnemyGroup(enemyPos));

	ReadConfig();
}

CEnemyManager::~CEnemyManager()
{
	for (CEnemyUnit* enemy : enemyUpdates) {
		if (enemy->IsDead()) {  // instance is not in enemyUnits
			delete enemy;
		}
	}
//	enemyUpdates.clear();
	for (auto& kv : enemyUnits) {
		delete kv.second;
	}
//	enemyUnits.clear();
	for (CEnemyFake* enemy : enemyFakes) {
		delete enemy;
	}
//	enemyFakes.clear();
}

void CEnemyManager::SetAuthority(CCircuitAI* authority)
{
	circuit = authority;
	auto handOver = [authority](CEnemyUnit* enemy) {
		const CCircuitDef* cdef = enemy->GetCircuitDef();
		enemy->HandOver(authority->GetSkirmishAIId(), (cdef != nullptr) ? authority->GetCircuitDef(cdef->GetId()) : nullptr);
	};
	std::for_each(enemyUpdates.begin(), enemyUpdates.end(), handOver);  // enemyUnits, and the dead not deleted yet
	std::for_each(enemyFakes.begin(), enemyFakes.end(), handOver);
}

CEnemyUnit* CEnemyManager::GetEnemyUnit(ICoreUnit::Id unitId) const
{
	auto it = enemyUnits.find(unitId);
	return (it != enemyUnits.end()) ? it->second : nullptr;
}

// Neutral or marked as none of our business right now, or a type that always is.
// IsNeutral works in los or radar, @see rts/ExternalAI/AICallback.cpp CAICallback::IsUnitNeutral
static bool IsIgnored(Unit* u, const CCircuitDef* cdef)
{
	return ((cdef != nullptr) && cdef->IsIgnore()) || u->IsNeutral() || (u->GetRulesParamFloat("ignoredByAI", 0.f) > 0.f);
}

void CEnemyManager::UpdateEnemyDatas(CQuadField& quadField)
{
//	static std::vector<CEnemyUnit*> batchUpdate;

	if (enemyIterator >= enemyUpdates.size()) {
		enemyIterator = 0;
	}
	enemyGarbage.clear();

	// stagger the Update's
	// -1 is for threat-draw and k-means frame
	unsigned int n = (enemyUpdates.size() / (THREAT_UPDATE_RATE - 1)) + 1;

	const int maxFrame = circuit->GetLastFrame() - FRAMES_PER_SEC * 60 * 20;
	while ((enemyIterator < enemyUpdates.size()) && (n != 0)) {
		CEnemyUnit* enemy = enemyUpdates[enemyIterator];
		if (enemy->IsDead()) {
			DeleteEnemyUnit(enemy);
			continue;
		}

		int frame = enemy->GetLastSeen();
		if ((frame != -1) && (maxFrame >= frame)) {
			GarbageEnemy(enemy);
			continue;
		}

		if (enemy->IsInRadarOrLOS()) {
			const AIFloat3& pos = enemy->GetUnit()->GetPos();
			if (CTerrainData::IsNotInBounds(pos)) {  // NOTE: Unit id validation. No EnemyDestroyed sometimes apparently
				GarbageEnemy(enemy);
				continue;
			}

			if (enemy->IsIgnore() && !IsIgnored(enemy->GetUnit(), enemy->GetCircuitDef())) {
				enemy->ClearIgnore();  // Zero-K keeps a building neutral only while it is barely started
			}
			enemy->UpdateInRadarData(pos);
			enemy->TrackStill(circuit->GetLastFrame());
			quadField.MovedEnemyUnit(enemy);

			if (enemy->IsInLOS()) {
				// NOTE: batch-reading hack
//				batchUpdate.push_back(enemy);
				enemy->UpdateInLosData();  // heavy on engine calls
			}
		}
		enemy->UpdateReload(reloadThrReady);  // quota.reload_threat_min: in LOS, kept out of it
		// Jumpers: flight, landing and reload (in LOS; out of it a flight ends when its guess says). A jump that is
		// ready again, or used, changes the reach of its threat
		const CCircuitDef* edef = enemy->GetCircuitDef();
		// (A commander's range is read off its rules params, so only in LOS; it is set again on entering LOS)
		if ((edef != nullptr) && edef->IsAbleToJump() && !edef->IsAbleToFly() && !enemy->IsFake()
			&& enemy->UpdateJump(circuit->GetLastFrame(), circuit->GetTerrainManager(), isJumpLand)
			&& (enemy->IsInLOS() || !edef->IsRoleComm()))
		{
			circuit->GetThreatMap()->SetEnemyUnitRange(enemy);
		}

		++enemyIterator;
		--n;
	}

//	if (!circuit->IsCheating()) {
//		// AI knows what units are in los, hence reduce the amount of useless
//		// engine InLos checks for each single param of the enemy unit
//		circuit->GetCheats()->SetEnabled(true);
//	}
//
//	for (CEnemyUnit* enemy : batchUpdate) {
//		enemy->UpdateInLosData();  // heavy on engine calls
//	}
//	batchUpdate.clear();
//
//	if (!circuit->IsCheating()) {
//		circuit->GetCheats()->SetEnabled(false);
//	}
}

const std::vector<CEnemyManager::SEnemyBlob>& CEnemyManager::GetBlobs(int frame, int seenFrames, bool isRaiders)
{
	SBlobCache& cache = blobCaches[isRaiders ? 1 : 0];
	std::vector<SEnemyBlob>& blobs = cache.blobs;
	if ((frame == cache.frame) && (seenFrames == cache.seenFrames)) {
		return blobs;
	}
	cache.frame = frame;
	cache.seenFrames = seenFrames;
	blobs.clear();

	constexpr size_t MAX_BLOBS = 8;
	static std::vector<SBlobMember> members;  // NOTE: micro-opt
	members.clear();
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* cdef = e->GetCircuitDef();
		// Known type, mobile, armed, finished, not proven gone; seen in LOS or radar now, or left radar recently
		// (lastSeen is set when an enemy leaves radar, -1 while it is in radar).
		// Surface fighters only: not aircraft, and able to shoot land or water (as the threat map's surface layer);
		// merging ground groups doesn't answer gunships or AA
		if ((cdef == nullptr) || !cdef->IsMobile() || cdef->IsAbleToFly()
			|| !(cdef->HasAntiLand() || cdef->HasAntiWater())
			|| e->IsHidden() || e->IsBeingBuilt() || (e->GetThreat() <= 0.f)
			|| (isRaiders && !cdef->IsEnemyRoleAny(CCircuitDef::RoleMask::RAIDER)))
		{
			continue;
		}
		const int lastSeen = e->GetLastSeen();
		if (!e->IsInRadarOrLOS() && ((lastSeen == -1) || (frame - lastSeen > seenFrames))) {
			continue;
		}
		SBlobMember m;
		m.pos = e->GetPos();
		m.threat = e->GetThreat();
		m.count = e->GetCountWeight();
		members.push_back(m);
	}
	MakeBlobs(members, MAX_BLOBS, blobs);
	// Remaining sums can be lower than a later seed's: keep hottest first
	std::sort(blobs.begin(), blobs.end(), [](const SEnemyBlob& a, const SEnemyBlob& b) { return a.threat > b.threat; });
	return blobs;
}

void CEnemyManager::MakeBlobs(std::vector<SBlobMember>& members, size_t maxBlobs, std::vector<SEnemyBlob>& outBlobs)
{
	outBlobs.clear();
	if (members.empty()) {
		return;
	}
	// O(n^2) once a second: a few hundred enemies at most
	const float sqRadius = SQUARE(BLOB_RADIUS);
	for (size_t i = 0; i < members.size(); ++i) {
		members[i].sum += members[i].threat;
		for (size_t j = i + 1; j < members.size(); ++j) {
			if (members[i].pos.SqDistance2D(members[j].pos) < sqRadius) {
				members[i].sum += members[j].threat;
				members[j].sum += members[i].threat;
			}
		}
	}
	// Greedy: the hottest untaken seed takes the untaken enemies around it
	std::sort(members.begin(), members.end(), [](const SBlobMember& a, const SBlobMember& b) { return a.sum > b.sum; });
	for (SBlobMember& seed : members) {
		if (seed.blob >= 0) {
			continue;
		}
		const int index = outBlobs.size();
		float threat = 0.f;
		float count = 0.f;
		for (SBlobMember& m : members) {
			if ((m.blob < 0) && (m.pos.SqDistance2D(seed.pos) < sqRadius)) {
				m.blob = index;
				threat += m.threat;
				count += m.count;
			}
		}
		outBlobs.push_back({seed.pos, threat, count});
		if (outBlobs.size() >= maxBlobs) {
			break;
		}
	}
}

void CEnemyManager::PrepareUpdate()
{
	CMapManager* mapMgr = circuit->GetMapManager();

	hostileDatas.clear();
	hostileDatas.reserve(mapMgr->GetHostileUnits().size() + mapMgr->GetEnemyFakes().size());
	for (auto& kv : mapMgr->GetHostileUnits()) {
		CEnemyUnit* e = kv.second;

		if (!mapMgr->HostileInLOS(e)) {
			continue;
		}

		hostileDatas.push_back(e->GetData());
	}

	const int frame = circuit->GetLastFrame();
	std::vector<CEnemyFake*> deadFakes;
	for (CEnemyFake* e : mapMgr->GetEnemyFakes()) {
		if (mapMgr->IsInLOS(e->GetPos()) || (frame >= e->GetTimeout())) {
			deadFakes.push_back(e);
		} else {
			hostileDatas.push_back(e->GetData());
		}
	}
	for (CEnemyFake* e : deadFakes) {
		circuit->GetAllyTeam()->UnregisterEnemyFake(e);
	}

	peaceDatas.clear();
	peaceDatas.reserve(mapMgr->GetPeaceUnits().size());
	for (auto& kv : mapMgr->GetPeaceUnits()) {
		CEnemyUnit* e = kv.second;

		if (!mapMgr->PeaceInLOS(e)) {
			continue;
		}

		peaceDatas.push_back(e->GetData());
	}
}

void CEnemyManager::EnqueueUpdate()
{
//	if (isUpdating) {
//		return;
//	}
	isUpdating = true;

	circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>(&CEnemyManager::Update, this),
											 std::make_shared<CGameTask>(&CEnemyManager::Apply, this));
}

bool CEnemyManager::UnitInLOS(CEnemyUnit* data)
{
	CCircuitDef::Id unitDefId = circuit->GetCallback()->Unit_GetDefId(data->GetId());
	if (unitDefId == -1) {  // doesn't work with globalLOS
		return false;
	}
	if ((data->GetCircuitDef() == nullptr) || data->GetCircuitDef()->GetId() != unitDefId) {
		CCircuitDef* cdef = circuit->GetCircuitDef(unitDefId);
		data->SetCircuitDef(cdef);
		data->SetCost(data->GetUnit()->GetRulesParamFloat("comm_cost", data->GetCost()));
		if (cdef->IsIgnore()) {
			data->SetIgnore();
			return false;
		}
	}
	return true;
}

std::pair<CEnemyUnit*, bool> CEnemyManager::RegisterEnemyUnit(ICoreUnit::Id unitId, bool isInLOS)
{
	Unit* e = WrappUnit::GetInstance(circuit->GetSkirmishAIId(), unitId);
	if (e == nullptr) {
		return std::make_pair(nullptr, true);  // true error
	}

	CCircuitDef* cdef = nullptr;
	if (isInLOS) {
		CCircuitDef::Id unitDefId = circuit->GetCallback()->Unit_GetDefId(unitId);
		if (unitDefId == -1) {  // doesn't work with globalLOS
			delete e;
			return std::make_pair(nullptr, false);
		}
		cdef = circuit->GetCircuitDef(unitDefId);
	}
	CEnemyUnit* data = new CEnemyUnit(unitId, e, cdef);

	enemyUnits[unitId] = data;
	enemyUpdates.push_back(data);

	if (IsIgnored(e, cdef)) {
		data->SetIgnore();
	}

	return std::make_pair(data, true);
}

CEnemyUnit* CEnemyManager::RegisterEnemyUnit(Unit* e)
{
	const ICoreUnit::Id unitId = e->GetUnitId();
	CEnemyUnit* data = GetEnemyUnit(unitId);
	CCircuitDef::Id unitDefId = circuit->GetCallback()->Unit_GetDefId(unitId);

	if (data != nullptr) {
		if ((data->GetCircuitDef() == nullptr) || data->GetCircuitDef()->GetId() != unitDefId) {
			CCircuitDef* cdef = circuit->GetCircuitDef(unitDefId);
			data->SetCircuitDef(cdef);
			data->SetCost(data->GetUnit()->GetRulesParamFloat("comm_cost", data->GetCost()));
		}
		if (IsIgnored(e, data->GetCircuitDef())) {
			data->SetIgnore();
		}
		delete e;
		return data;
	}

	CCircuitDef* cdef = circuit->GetCircuitDef(unitDefId);
	data = new CEnemyUnit(unitId, e, cdef);

	enemyUnits[unitId] = data;
	enemyUpdates.push_back(data);

	if (IsIgnored(e, cdef)) {
		data->SetIgnore();
	}

	return data;
}

CEnemyFake* CEnemyManager::RegisterEnemyFake(CCircuitDef* cdef, const AIFloat3& pos, int timeout)
{
	CEnemyFake* data = new CEnemyFake(cdef, pos, timeout);
	enemyFakes.insert(data);
	return data;
}

void CEnemyManager::UnregisterEnemyFake(CEnemyFake* data)
{
	enemyFakes.erase(data);
	delete data;
}

void CEnemyManager::UnregisterEnemyUnit(CEnemyUnit* data)
{
	enemyUnits.erase(data->GetId());
	data->SetDead();
}

void CEnemyManager::DeleteEnemyUnit(CEnemyUnit* data)
{
	enemyUpdates[enemyIterator] = enemyUpdates.back();
	enemyUpdates.pop_back();

	delete data;
}

void CEnemyManager::GarbageEnemy(CEnemyUnit* enemy)
{
	enemyGarbage.push_back(enemy->GetId());
	UnregisterEnemyUnit(enemy);
	++enemyIterator;
}

float CEnemyManager::GetArmyCostWeight(const CEnemyUnit* e, int frame, float halfLife) const
{
	const CCircuitDef* cdef = e->GetCircuitDef();
	// Mobile, its type known (seen in LOS once), no constructors or commanders. A nanoframe in LOS doesn't count yet
	// (ours count once finished); out of LOS its flag is stale, as it may have finished, so it counts
	if ((cdef == nullptr) || !cdef->IsMobile() || cdef->IsBuilder()
		|| cdef->IsEnemyRoleAny(CCircuitDef::GetMask(ROLE_TYPE(COMM))) || !e->IsKnown(frame)
		|| (e->IsBeingBuilt() && e->IsInLOS()))
	{
		return 0.f;
	}
	return GetSeenShare(e, frame, halfLife);
}

float CEnemyManager::GetSeenShare(const CEnemyUnit* e, int frame, float halfLife)
{
	const int lastSeen = e->GetLastSeen();  // -1 while in radar or LOS
	if ((halfLife > 0.f) && !e->IsInRadarOrLOS() && (lastSeen >= 0)) {
		return std::exp2(-(frame - lastSeen) / halfLife);
	}
	return 1.f;
}

float CEnemyManager::GetMobileCostNoCommFaded(int frame, float halfLife) const
{
	float cost = 0.f;
	for (const auto& kv : enemyUnits) {
		cost += kv.second->GetCost() * GetArmyCostWeight(kv.second, frame, halfLife);
	}
	return cost;
}

std::string CEnemyManager::GetMobileCostReport(int frame, float halfLife) const
{
	struct SType { int count = 0; int hidden = 0; float cost = 0.f; };
	std::map<const CCircuitDef*, SType> types;
	float inView = 0.f, hidden = 0.f, hiddenRaw = 0.f;
	int numView = 0, numHidden = 0;
	for (const auto& kv : enemyUnits) {
		const CEnemyUnit* e = kv.second;
		const float weight = GetArmyCostWeight(e, frame, halfLife);
		if (weight <= 0.f) {
			continue;
		}
		const float cost = e->GetCost() * weight;
		SType& t = types[e->GetCircuitDef()];
		++t.count;
		t.cost += cost;
		if (!e->IsInRadarOrLOS() && (e->GetLastSeen() >= 0)) {
			++t.hidden;
			hidden += cost;
			hiddenRaw += e->GetCost();
			++numHidden;
		} else {
			inView += cost;
			++numView;
		}
	}
	std::vector<std::pair<const CCircuitDef*, SType>> top(types.begin(), types.end());
	std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.cost > b.second.cost; });
	std::string msg = utils::float_to_string(inView, "in view %.0f m") + utils::int_to_string(numView, " (%i)")
			+ utils::float_to_string(hidden, ", hidden %.0f m") + utils::int_to_string(numHidden, " (%i")
			+ utils::float_to_string(hiddenRaw, ", %.0f unfaded)") + "; top:";
	for (size_t i = 0; (i < top.size()) && (i < 6); ++i) {
		const SType& t = top[i].second;
		msg += " " + std::string(top[i].first->GetDef()->GetName()) + utils::int_to_string(t.count, " %ix")
				+ utils::float_to_string(t.cost, " %.0f");
		if (t.hidden > 0) {
			msg += utils::int_to_string(t.hidden, " (%i hidden)");
		}
	}
	return msg;
}

void CEnemyManager::AddEnemyCost(const CEnemyUnit* e)
{
	CCircuitDef* cdef = e->GetCircuitDef();
	assert(cdef != nullptr);

	const CCircuitDef::RoleT roleSize = CCircuitDef::GetRoleNames().size();
	for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
		if (cdef->IsEnemyRoleAny(CCircuitDef::GetMask(type))) {
			SEnemyInfo& info = enemyInfos[type];
			info.cost   += e->GetCost();
			info.threat += cdef->GetThreat();
		}
	}
	enemyDefCosts[cdef->GetId()] += e->GetCost();
	if (cdef->IsMobile()) {
		mobileThreat += cdef->GetThreat() * initThrMod.inMobile;
		enemyMobileCost += e->GetCost();
	} else {
		staticThreat += cdef->GetThreat() * initThrMod.inStatic;
	}
}

void CEnemyManager::DelEnemyCost(const CEnemyUnit* e)
{
	CCircuitDef* cdef = e->GetCircuitDef();
	assert(cdef != nullptr);

	const CCircuitDef::RoleT roleSize = CCircuitDef::GetRoleNames().size();
	for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
		if (cdef->IsEnemyRoleAny(CCircuitDef::GetMask(type))) {
			SEnemyInfo& info = enemyInfos[type];
			info.cost   = std::max(info.cost   - e->GetCost(),      0.f);
			info.threat = std::max(info.threat - cdef->GetThreat(), 0.f);
		}
	}
	float& defCost = enemyDefCosts[cdef->GetId()];
	defCost = std::max(defCost - e->GetCost(), 0.f);
	if (cdef->IsMobile()) {
		mobileThreat = std::max(mobileThreat - cdef->GetThreat() * initThrMod.inMobile, 0.f);
		enemyMobileCost = std::max(enemyMobileCost - e->GetCost(), 0.f);
	} else {
		staticThreat = std::max(staticThreat - cdef->GetThreat() * initThrMod.inStatic, 0.f);
	}
}

bool CEnemyManager::IsEnemyNear(const AIFloat3& pos, float maxThreat)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float sqBaseRad = SQUARE(militaryMgr->GetBaseDefRange());
	const float sqCommRad = SQUARE(militaryMgr->GetCommDefRad(basePos.distance2D(pos)));
	for (const CEnemyManager::SEnemyGroup& group : enemyGroups) {
		if ((group.threat > 0.01f) && (group.threat < maxThreat)
			&& (basePos.SqDistance2D(group.pos) < sqBaseRad)
			&& (pos.SqDistance2D(group.pos) < sqCommRad)
			&& (inflMap->GetAllyDefendInflAt(group.pos) > INFL_EPS))
		{
			return true;
		}
	}
	return false;
}

void CEnemyManager::UpdateAreaUsers(CCircuitAI* ai)
{
	if (isAreaUpdated) {
		return;
	}
	isAreaUpdated = true;

	enemyAreas.clear();
	CTerrainManager* terrainMgr = ai->GetTerrainManager();
	const std::vector<STerrainMapMobileType>& mobileTypes = terrainMgr->GetMobileTypes();
	for (const CEnemyManager::SEnemyGroup& group : enemyGroups) {
		const int iS = terrainMgr->GetSectorIndex(group.pos);
		for (const STerrainMapMobileType& mt : mobileTypes) {
			const STerrainMapArea* area = mt.sector[iS].area;
			if (area != nullptr) {
				enemyAreas.insert(area);
			}
		}
	}
}

void CEnemyManager::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const Json::Value& quotas = root["quota"];
	const Json::Value& qthrMod = quotas["thr_mod"];

	initThrMod.inMobile = qthrMod.get("mobile", 1.f).asFloat();
	initThrMod.inStatic = qthrMod.get("static", 0.f).asFloat();
	maxAAThreat = quotas.get("aa_threat", 42.f).asFloat();
	isJumpLand = quotas.get("jump_land", true).asBool();
	// Long reloads: no threat on the raid view right after a shot (CEnemyUnit::UpdateReload). Off by default. Per type
	// (its sole weapon reloads longer than reload_threat_min), mobile only unless its behaviour block says otherwise
	const Json::Value& reloadMin = quotas.get("reload_threat_min", 0.f);
	const Json::Value& reloadReady = quotas.get("reload_threat_ready", 0.75f);
	int minReload = 0;  // frames; 0 = off
	if (reloadMin.isNumeric() && (reloadMin.asFloat() >= 0.f) && reloadReady.isNumeric()
		&& (reloadReady.asFloat() >= 0.f) && (reloadReady.asFloat() <= 1.f))
	{
		minReload = int(reloadMin.asFloat() * FRAMES_PER_SEC);
		reloadThrReady = reloadReady.asFloat();
	} else {
		circuit->LOG("CONFIG %s: quota.reload_threat_min must be a number >= 0 and quota.reload_threat_ready one 0..1;"
				" the reload rule is off", circuit->GetSetupManager()->GetConfigName().c_str());
	}
	const Json::Value& behaviours = root["behaviour"];
	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		const CCircuitDef::SFireWeapon* fire = cdef.GetSoleFireWeapon();
		const Json::Value& own = behaviours[cdef.GetDef()->GetName()]["reload_threat"];
		cdef.SetReloadThreat((minReload > 0) && (fire != nullptr) && (fire->reload > minReload) && !cdef.IsDynamicComm()
				&& (own.isBool() ? own.asBool() : cdef.IsMobile()));
	}
}

/*
 * 2d only, ignores y component.
 * @see KAIK/AttackHandler::KMeansIteration for general reference
 */
void CEnemyManager::KMeansIteration()
{
	SGroupData& groupData = *GetNextGroupData();

	// calculate a new K. change the formula to adjust max K, needs to be 1 minimum.
	constexpr int KMEANS_BASE_MAX_K = 32;
	const auto enemySize = hostileDatas.size() + peaceDatas.size();
	int newK = std::min(KMEANS_BASE_MAX_K, 1 + (int)sqrtf(enemySize));

	// change the number of means according to newK
	assert(newK > 0/* && enemyGoups.size() > 0*/);
	// add a new means, just use one of the positions
	AIFloat3 newMeansPosition = hostileDatas.empty()
			? (peaceDatas.empty() ? enemyPos : peaceDatas.begin()->pos)
			: hostileDatas.begin()->pos;
//	newMeansPosition.y = circuit->GetMap()->GetElevationAt(newMeansPosition.x, newMeansPosition.z) + K_MEANS_ELEVATION;
	groupData.enemyGroups.resize(newK, SEnemyGroup(newMeansPosition));

	// check all positions and assign them to means, complexity n*k for one iteration
	std::vector<int> unitsClosestMeanID(enemySize, -1);
	std::vector<int> numUnitsAssignedToMean(newK, 0);

	{
		int i = 0;
		for (const std::vector<SEnemyData>& datas : {hostileDatas, peaceDatas}) {
			for (const SEnemyData& enemy : datas) {
				float closestDistance = std::numeric_limits<float>::max();
				int closestIndex = -1;

				for (int m = 0; m < newK; m++) {
					const AIFloat3& mean = groupData.enemyGroups[m].pos;
					float distance = enemy.pos.SqDistance2D(mean);

					if (distance < closestDistance) {
						closestDistance = distance;
						closestIndex = m;
					}
				}

				// position i is closest to the mean at closestIndex
				unitsClosestMeanID[i++] = closestIndex;
				numUnitsAssignedToMean[closestIndex]++;
			}
		}
	}

	// change the means according to which positions are assigned to them
	// use meanAverage for indexes with 0 pos'es assigned
	// make a new means list
//	std::vector<AIFloat3> newMeans(newK, ZeroVector);
	std::vector<SEnemyGroup>& newMeans = groupData.enemyGroups;
	for (unsigned i = 0; i < newMeans.size(); i++) {
		SEnemyGroup& eg = newMeans[i];
		eg.units.clear();
		eg.units.reserve(numUnitsAssignedToMean[i]);
		eg.pos = ZeroVector;
		std::fill(eg.roleCosts.begin(), eg.roleCosts.end(), 0.f);
		eg.cost = 0.f;
		eg.threat = 0.f;
	}

	{
		int i = 0;
		for (const std::vector<SEnemyData>& datas : {hostileDatas, peaceDatas}) {
			for (const SEnemyData& enemy : datas) {
				int meanIndex = unitsClosestMeanID[i++];
				SEnemyGroup& eg = newMeans[meanIndex];

				// don't divide by 0
				float num = std::max(1, numUnitsAssignedToMean[meanIndex]);
				eg.pos += enemy.pos / num;

				if (!enemy.IsFake()) {
					eg.units.push_back(enemy.id);
				}

				if (enemy.cdef != nullptr) {
					eg.roleCosts[enemy.cdef->GetMainRole()] += enemy.cost;
					if (!enemy.cdef->IsMobile() || enemy.IsInRadarOrLOS()) {
						eg.cost += enemy.cost;
					}
					eg.threat += enemy.threat * (enemy.cdef->IsMobile() ? initThrMod.inMobile : initThrMod.inStatic);
				} else {
					eg.threat += enemy.threat;
				}
			}
		}
	}

	// do a check and see if there are any empty means and set the height
	groupData.enemyPos = ZeroVector;
	groupData.maxThreatGroupIdx = 0;
	for (int i = 0; i < newK; i++) {
		// if a newmean is unchanged, set it to the new means pos instead of (0, 0, 0)
		if (newMeans[i].pos == ZeroVector) {
			newMeans[i] = newMeansPosition;
		} else {
			// get the proper elevation for the y-coord
//			newMeans[i].pos.y = circuit->GetMap()->GetElevationAt(newMeans[i].pos.x, newMeans[i].pos.z) + K_MEANS_ELEVATION;
		}
		groupData.enemyPos += newMeans[i].pos;
		if (newMeans[groupData.maxThreatGroupIdx].threat < newMeans[i].threat) {
			groupData.maxThreatGroupIdx = i;
		}
	}
	groupData.enemyPos /= newK;

//	return newMeans;
}

void CEnemyManager::Prepare(SGroupData& groupData)
{
	groupData.enemyGroups = pGroupData.load()->enemyGroups;
}

void CEnemyManager::Update()
{
	Prepare(*GetNextGroupData());

	KMeansIteration();
}

void CEnemyManager::Apply()
{
	SwapBuffers();
	isUpdating = false;
}

void CEnemyManager::SwapBuffers()
{
	pGroupData = GetNextGroupData();
	SGroupData& groupData = *pGroupData.load();
	enemyGroups.swap(groupData.enemyGroups);
	enemyPos = groupData.enemyPos;
	maxThreatGroupIdx = groupData.maxThreatGroupIdx;
}

} // namespace circuit
