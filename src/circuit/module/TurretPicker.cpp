/*
 * TurretPicker.cpp
 *
 *  Created on: Nov 11, 2026
 *      Author: Claude
 */

#include "module/TurretPicker.h"
#include "map/ThreatMap.h"
#include "module/AllyCover.h"
#include "module/BuilderManager.h"
#include "module/EconomyManager.h"
#include "module/Frontline.h"
#include "module/MilitaryManager.h"
#include "resource/EnergyGrid.h"
#include "resource/MetalManager.h"
#include "setup/SetupManager.h"
#include "task/builder/DefenceTask.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitDef.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Defines.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include "json/json.h"

#include "Log.h"
#include "spring/SpringCallback.h"
#include "UnitDef.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>

namespace circuit {

using namespace springai;

#define CELL			64.f  // the candidate grid
#define MAX_TRAFFIC		64  // heaviest traffic cells kept as targets
#define JOB_TIMEOUT		(FRAMES_PER_SEC * 30)  // with no builder on it, as the cornered defence's
#define MAX_SHOWN		300  // candidates kept for the overlay
#define SEEN_FRAMES		(FRAMES_PER_SEC * 180)  // an enemy building out of radar and sight longer is no target
#define KEEP_SHARE		0.75f  // of the order's threshold, that a job keeps on arrival
#define SHIELD_LOG_FRAMES	(FRAMES_PER_SEC * 60)

CTurretPicker::CTurretPicker(CCircuitAI* circuit)
		: circuit(circuit)
		, inflRadius(2048.f)
{
	ReadConfig();
}

CTurretPicker::~CTurretPicker()
{
}

void CTurretPicker::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
	const Json::Value& turret = root["turret"];
	SConfig& c = config;
	c.radius = turret.get("radius", c.radius).asFloat();
	c.minValue = turret.get("min_value", c.minValue).asFloat();
	c.traffic = turret.get("traffic", c.traffic).asFloat();
	c.horizon = turret.get("horizon", c.horizon).asFloat();
	c.ally = turret.get("ally", c.ally).asFloat();
	c.enemy = turret.get("enemy", c.enemy).asFloat();
	c.front = turret.get("front", c.front).asFloat();
	c.foremost = turret.get("foremost", c.foremost).asFloat();
	c.view = turret.get("view", c.view).asFloat();
	c.height = turret.get("height", c.height).asFloat();
	c.choke = turret.get("choke", c.choke).asFloat();
	c.chokeDepth = turret.get("choke_depth", c.chokeDepth).asFloat();
	c.chokeEcon = turret.get("choke_econ", c.chokeEcon).asFloat();
	c.chokeEnemy = turret.get("choke_enemy", c.chokeEnemy).asFloat();
	c.chokeCap = turret.get("choke_cap", c.chokeCap).asFloat();
	c.chokeShield = turret.get("choke_shield", c.chokeShield).asFloat();
	c.protectRange = std::min(std::max(turret.get("protect_range", c.protectRange).asFloat(), 0.f), 1.f);
	c.isAfterFlee = turret.get("after_flee", c.isAfterFlee).asBool();
	c.afterFleeSince = turret.get("after_flee_since", c.afterFleeSince).asFloat();
	c.defendedRadius = turret.get("defended_radius", c.defendedRadius).asFloat();
	c.isNearEnemy = turret.get("near_enemy", c.isNearEnemy).asBool();
	c.isShortChoke = turret.get("short_choke", c.isShortChoke).asBool();
	c.shortChokeReach = turret.get("short_choke_reach", c.shortChokeReach).asFloat();
	c.isEnemyLine = turret.get("enemy_line", c.isEnemyLine).asBool();
	c.enemyLineReach = turret.get("enemy_line_reach", c.enemyLineReach).asFloat();
	c.isEnemyLineFirst = turret.get("enemy_line_first", c.isEnemyLineFirst).asBool();
	c.enemyLineBudget = turret.get("enemy_line_budget", c.enemyLineBudget).asFloat();
	c.isArtillery = turret.get("artillery", c.isArtillery).asBool();
	c.artilleryReach = turret.get("artillery_reach", c.artilleryReach).asFloat();
	c.heavySince = std::max(turret.get("heavy_since", c.heavySince).asFloat(), 0.f);
	c.heavyShort = std::max(turret.get("heavy_short", c.heavyShort).asFloat(), 0.f);
	c.heavyBudget = utils::clamp(turret.get("heavy_budget", c.heavyBudget).asFloat(), 0.f, 1.f);
	c.heavyInterval = std::max(turret.get("heavy_interval", c.heavyInterval).asFloat(), 1.f);
	c.heavyEnergy = std::max(turret.get("heavy_energy", c.heavyEnergy).asFloat(), 0.f);
	c.heavyMinValue = turret.get("heavy_min_value", c.heavyMinValue).asFloat();
	c.heavyCover = std::max(turret.get("heavy_cover", c.heavyCover).asFloat(), 0.f);
	c.heavyShortValue = std::max(turret.get("heavy_short_value", c.heavyShortValue).asFloat(), 0.f);
	c.heavyHelpers = std::max(turret.get("heavy_helpers", c.heavyHelpers).asInt(), 0);
	c.heavyHelperReach = std::max(turret.get("heavy_helper_reach", c.heavyHelperReach).asFloat(), 0.f);
	auto readSweep = [&turret](const std::string& name, SConfig::SSweepKind& k) {
		k.since = std::max(turret.get(name + "_since", k.since).asFloat(), 0.f);
		k.budget = utils::clamp(turret.get(name + "_budget", k.budget).asFloat(), 0.f, 1.f);
		k.interval = std::max(turret.get(name + "_interval", k.interval).asFloat(), 1.f);
		k.energy = std::max(turret.get(name + "_energy", k.energy).asFloat(), 0.f);
		k.minValue = turret.get(name + "_min_value", k.minValue).asFloat();
		k.cover = std::max(turret.get(name + "_cover", k.cover).asFloat(), 0.f);
		k.helpers = std::max(turret.get(name + "_helpers", k.helpers).asInt(), 0);
	};
	readSweep("arty", c.arty);
	readSweep("silo", c.silo);
	c.siloRange = std::max(turret.get("silo_range", c.siloRange).asFloat(), 1.f);
	c.siloMaxFront = turret.get("silo_max_front", c.siloMaxFront).asFloat();
	c.siloTargetCost = turret.get("silo_target_cost", c.siloTargetCost).asFloat();
	c.siloTargetHealth = turret.get("silo_target_health", c.siloTargetHealth).asFloat();
	c.bigGridPylons = turret.get("big_grid_pylons", c.bigGridPylons).asInt();
	c.bigGridMargin = turret.get("big_grid_margin", c.bigGridMargin).asFloat();
	c.bigArtyRange = std::max(turret.get("big_arty_range", c.bigArtyRange).asFloat(), 0.f);
	c.enemyReach = turret.get("enemy_reach", c.enemyReach).asFloat();
	c.allyRadius = turret.get("ally_radius", c.allyRadius).asFloat();
	c.cooldown = turret.get("cooldown", c.cooldown).asFloat();
	c.isCreep = turret.get("creep", c.isCreep).asBool();
	c.isCreepMex = turret.get("creep_mex", c.isCreepMex).asBool();
	c.creepBuilders = turret.get("creep_builders", c.creepBuilders).asInt();
	c.creepIncome = turret.get("creep_income", c.creepIncome).asFloat();
	c.creepInterval = turret.get("creep_interval", c.creepInterval).asFloat();
	c.creepStep = turret.get("creep_step", c.creepStep).asFloat();
	c.creepMargin = turret.get("creep_margin", c.creepMargin).asFloat();
	c.creepRadius = turret.get("creep_radius", c.creepRadius).asFloat();
	c.creepLosses = turret.get("creep_losses", c.creepLosses).asInt();
	c.creepBudget = turret.get("creep_budget", c.creepBudget).asFloat();
	c.crowdRadius = turret.get("crowd_radius", c.crowdRadius).asFloat();
	c.crowdCount = turret.get("crowd_count", c.crowdCount).asInt();
	c.crowdCredit = turret.get("crowd_credit", c.crowdCredit).asFloat();
	c.sameRadius = turret.get("same_radius", c.sameRadius).asFloat();
	// A list of def names (the defaults when the key is missing); a name that isn't a unit, or a turret, is logged
	auto readDefs = [&](const std::string& key, const Json::Value& list, std::vector<std::string> names, bool isTurret) {
		if (list.isArray()) {
			names.clear();
			for (const Json::Value& name : list) {
				names.push_back(name.asString());
			}
		}
		std::vector<CCircuitDef*> defs;
		for (const std::string& name : names) {
			CCircuitDef* cdef = circuit->GetCircuitDef(name.c_str());
			if ((cdef != nullptr) && (!isTurret || (cdef->IsAttacker() && !cdef->IsMobile()))) {
				defs.push_back(cdef);
			} else {
				circuit->LOG("CONFIG %s: turret.%s '%s' is not a %s, ignored", cfgName.c_str(), key.c_str(), name.c_str(),
						isTurret ? "turret" : "unit");
			}
		}
		return defs;
	};
	c.light = readDefs("light", turret["light"], {"turretlaser", "turretmissile"}, true);
	c.heavy = readDefs("heavy", turret["heavy"], {}, true);  // missing: off
	c.arty.defs = readDefs("arty", turret["arty"], {}, true);  // missing: off
	c.silo.defs = readDefs("silo", turret["silo"], {}, false);  // missing: off. A silo is unarmed
	c.silo.defs.erase(std::remove_if(c.silo.defs.begin(), c.silo.defs.end(), [&](const CCircuitDef* cdef) {
		if (cdef->IsMissileSilo()) {
			return false;
		}
		circuit->LOG("CONFIG %s: turret.silo '%s' is not a missile silo, ignored", cfgName.c_str(), cdef->GetDef()->GetName());
		return true;
	}), c.silo.defs.end());
	c.notDefence = readDefs("not_defence", turret["not_defence"], {"staticheavyarty", "zenith", "mahlazer",
			"starlight_satellite", "raveparty", "staticnuke", "staticantinuke"}, false);
	const Json::Value& tiers = turret["tiers"];
	if (tiers.isArray()) {
		c.tiers.clear();
		for (unsigned i = 0; i < tiers.size(); ++i) {
			const std::string key = "tiers[" + std::to_string(i) + "].defs";
			SConfig::STier tier = {tiers[i].get("mex", 1.f).asFloat(), readDefs(key, tiers[i]["defs"], {}, true)};
			if (!tier.defs.empty()) {
				c.tiers.push_back(tier);
			}
		}
	} else {
		c.tiers = {{0.4f, readDefs("tiers", Json::Value(), {"turretriot", "turretgauss"}, true)},
				{0.55f, readDefs("tiers", Json::Value(), {"turretheavylaser"}, true)}};
	}
	std::stable_sort(c.tiers.begin(), c.tiers.end(), [](const SConfig::STier& a, const SConfig::STier& b) {
		return a.mexShare < b.mexShare;
	});
	inflRadius = DEFAULT_SLACK * 4 * root["defence"].get("infl_rad", 5.f).asFloat();  // CInfluenceMap::AddTerritory's
}

float CTurretPicker::GetMexShare() const
{
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const int spotCount = metalMgr->GetSpots().size();
	if (spotCount == 0) {
		return 0.f;
	}
	metalMgr->MarkAllyMexes();  // once a frame at most
	return float(metalMgr->GetMexCount()) / spotCount;
}

bool CTurretPicker::IsLight(const CCircuitDef* def) const
{
	return std::find(config.light.begin(), config.light.end(), def) != config.light.end();
}

bool CTurretPicker::RefuseCrowdedLight(const CCircuitDef* def, const AIFloat3& pos, const char* caller)
{
	if ((config.crowdCount <= 0) || !IsLight(def)) {
		return false;
	}
	const int count = CountLight(pos);
	if (count < config.crowdCount) {
		return false;
	}
	const float credit = circuit->GetMilitaryManager()->CreditTurret(config.crowdCredit);
	circuit->DLOG("TURRET %s: no %s at (%.0f, %.0f), %i+ light turrets within %.0f; +%.0f to the turret account", caller,
			def->GetDef()->GetName(), pos.x, pos.z, count, config.crowdRadius, credit);
	return true;
}

bool CTurretPicker::IsLightCrowded(const AIFloat3& pos) const
{
	return (config.crowdCount > 0) && (CountLight(pos) >= config.crowdCount);
}

void CTurretPicker::ForEachTurretNear(const AIFloat3& pos, float radius, const IBuilderTask* skip,
		const std::function<void (const STurretNear&)>& fn) const
{
	COOAICallback* clb = circuit->GetCallback();
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const int frame = circuit->GetLastFrame();
	auto units = clb->GetFriendlyUnitsIn(pos, radius, false);  // a copy: the callback's buffer is shared
	for (Unit* u : units) {
		if (u == nullptr) {
			continue;
		}
		const int id = u->GetUnitId();
		const CCircuitDef::Id defId = clb->Unit_GetDefId(id);
		const CCircuitDef* cdef = circuit->IsValidUnitDefId(defId) ? circuit->GetCircuitDef(defId) : nullptr;
		if (!IsDefence(cdef) && !IsSilo(cdef)) {
			continue;
		}
		CCircuitUnit* own = circuit->GetTeamUnit(id);
		if (own == nullptr) {
			fn({cdef, u->GetPos(), "an ally's", nullptr});
			continue;
		}
		IBuilderTask* job = own->GetUnit()->IsBeingBuilt() ? builderMgr->GetFrameJob(own) : nullptr;
		if ((job == nullptr) ? !own->GetUnit()->IsBeingBuilt() : (job != skip)) {
			fn({cdef, own->GetPos(frame), "one of ours", job});
		}
	}
	utils::free_clear(units);
	const float sqRadius = SQUARE(radius);
	builderMgr->ForEachQueuedTower([&](IBuilderTask* t) {
		const AIFloat3& tpos = t->GetPosition();
		if ((t != skip) && IsDefence(t->GetBuildDef()) && (tpos.SqDistance2D(pos) <= sqRadius)) {
			fn({t->GetBuildDef(), tpos, "a job of ours", t});
		}
	});
}

std::optional<CTurretPicker::STurretNear> CTurretPicker::FindSameTurret(const CCircuitDef* def, const AIFloat3& pos,
		const IBuilderTask* skip) const
{
	if ((config.sameRadius <= 0.f) || (!IsDefence(def) && !IsSilo(def))) {
		return std::nullopt;
	}
	std::vector<STurretNear> turrets;
	ForEachTurretNear(pos, config.sameRadius, skip, [&turrets](const STurretNear& t) { turrets.push_back(t); });
	const STurretNear* same = FindSame(turrets, def, pos);
	return (same != nullptr) ? std::optional<STurretNear>(*same) : std::nullopt;
}

const CTurretPicker::STurretNear* CTurretPicker::FindSame(const std::vector<STurretNear>& turrets,
		const CCircuitDef* def, const AIFloat3& pos) const
{
	const STurretNear* best = nullptr;
	float bestSq = SQUARE(config.sameRadius);
	for (const STurretNear& t : turrets) {
		const float sq = t.pos.SqDistance2D(pos);
		if ((t.def == def) && (sq < bestSq)) {
			best = &t;
			bestSq = sq;
		}
	}
	return best;
}

int CTurretPicker::CountLight(const AIFloat3& pos) const
{
	int count = 0;
	ForEachTurretNear(pos, config.crowdRadius, nullptr, [this, &count](const STurretNear& t) {
		count += IsLight(t.def) ? 1 : 0;
	});
	return count;
}

int CTurretPicker::GetTier(const CCircuitDef* def) const
{
	for (unsigned i = 0; i < config.tiers.size(); ++i) {
		const std::vector<CCircuitDef*>& defs = config.tiers[i].defs;
		if (std::find(defs.begin(), defs.end(), def) != defs.end()) {
			return i + 1;
		}
	}
	return 0;
}

bool CTurretPicker::IsDefence(const CCircuitDef* cdef) const
{
	return (cdef != nullptr) && !cdef->IsMobile() && cdef->IsAttacker() && !cdef->IsMobileBuilding()
		&& (std::find(config.notDefence.begin(), config.notDefence.end(), cdef) == config.notDefence.end());
}

bool CTurretPicker::IsGroundGun(const CCircuitDef* cdef) const
{
	return IsDefence(cdef) && cdef->HasAntiLand();
}

bool CTurretPicker::IsEnemyBuilding(const CEnemyInfo* enemy, bool isFresh) const
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	return !enemy->IsHidden() && (edef != nullptr) && !edef->IsMobile() && !edef->IsMobileBuilding()
		&& !enemy->GetData()->IsFake() && (!isFresh || enemy->IsRecentlySeen(circuit->GetLastFrame(), SEEN_FRAMES));
}

IBuilderTask* CTurretPicker::Order(const STurretOrder& order)
{
	const auto t0 = std::chrono::steady_clock::now();
	if (order.builder == nullptr) {
		return nullptr;
	}
	CCircuitUnit* builder = order.builder;
	const int frame = circuit->GetLastFrame();
	const AIFloat3 centre = utils::is_valid(order.centre) ? order.centre : builder->GetPos(frame);
	const float radius = (order.radius >= 0.f) ? order.radius : config.radius;
	const std::string who = std::string(order.caller) + (order.IsCreep() ? ", queued, searched for " : ", by ")
			+ builder->GetCircuitDef()->GetDef()->GetName() + utils::int_to_string(builder->GetId(), " %i");
	last = SLast();
	last.frame = frame;
	last.centre = centre;
	last.radius = radius;
	auto say = [this, &t0](const std::string& text) {
		const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
		last.line = text + utils::float_to_string(ms, ", %.2f ms");
		circuit->DLOG("TURRET %s", last.line.c_str());
	};

	std::vector<CCircuitDef*> defs = GetDefs(order, centre);
	if (defs.empty()) {
		say(who + ": nothing, no def it can build");
		return nullptr;
	}
	float maxRange = 0.f;
	for (CCircuitDef* def : defs) {
		maxRange = std::max(maxRange, GetRange(def));
	}
	SGather gather = Gather(centre, radius, maxRange, -RgtVector, true, defs);
	gather.isAlly = order.isAlly;
	if (config.sameRadius > 0.f) {  // turret.same_radius
		ForEachTurretNear(centre, radius + config.sameRadius, nullptr, [&gather](const STurretNear& t) {
			gather.sames.push_back(t);
		});
	}
	if (order.IsCreep()) {
		GatherGuns(gather);
	}
	GatherShort(gather, order.shortChoke);
	last.grid = MakeGrid(builder, gather);

	// The heaviest tier with a spot worth its cost, and in it the def whose best spot has the most value per metal;
	// while none is found, the last tried. Heaviest first, so a lighter tier isn't searched once one is found. The
	// porcupine list (no defs given: the overlay's test) is one tier
	auto tierOf = [this, &order](const CCircuitDef* def) {
		return (order.defs.empty() || order.isListOrder) ? 0 : GetTier(def);
	};
	std::stable_sort(defs.begin(), defs.end(), [&tierOf](const CCircuitDef* a, const CCircuitDef* b) {
		return tierOf(a) > tierOf(b);
	});
	int bestTier = -1;
	float bestPerCost = -1.f;
	float bestBasePerCost = 0.f;  // for the log, worth or not
	for (CCircuitDef* def : defs) {
		const int tier = tierOf(def);
		if (tier < bestTier) {
			break;
		}
		SDefResult res = SearchDef(def, builder, gather, last.grid.passed);
		const float cost = std::max(def->GetCostM(), 1.f);
		bestBasePerCost = std::max(bestBasePerCost, res.search.bestBase / cost);
		const float perCost = res.search.IsFound() ? res.search.scored.front().terms.value / cost : -1.f;
		if (!last.isFound || (res.search.IsFound() && (perCost > bestPerCost))) {
			last.isFound = res.search.IsFound();
			bestTier = last.isFound ? tier : -1;
			bestPerCost = perCost;
			last.res = std::move(res);
		}
		if (order.isListOrder && last.isFound) {
			break;  // the first in the caller's order with a spot worth its cost
		}
	}
	const SDefResult& res = last.res;

	if (!last.isFound && !order.isDryRun) {
		auto count = [&](Reject r) {
			return last.grid.counts[static_cast<int>(r)] + res.counts[static_cast<int>(r)];
		};
		const std::string reason = !res.search.scored.empty()
				? utils::float_to_string(bestBasePerCost, "the best at %.2f x cost")
				: (res.search.unfinished > 0) ? "no buildable spot among the best"
				: !last.grid.passed.empty() ? "nothing in range worth its cost" : "no spot";
		say(who + ": nothing, " + reason + utils::int_to_string(last.grid.passed.size(), " (%i passed")
				+ utils::int_to_string(count(Reject::INFLUENCE), ", %i outside our influence")
				+ utils::int_to_string(count(Reject::THREAT), ", %i threatened")
				+ utils::int_to_string(count(Reject::SITE), ", %i not buildable")
				+ utils::int_to_string(count(Reject::SAME), ", %i near one of its type")
				+ utils::int_to_string(count(Reject::REACH), ", %i out of reach")
				+ utils::int_to_string(count(Reject::UNSAFE), ", %i unsafe")
				+ utils::int_to_string(count(Reject::GRID), ", %i out of grid reach")
				+ utils::int_to_string(count(Reject::COVER), ", %i short of allied cover")
				+ utils::int_to_string(count(Reject::ARTY), ", %i in enemy artillery range")
				+ utils::int_to_string(count(Reject::LANE), ", %i on a lane")
				+ utils::int_to_string(count(Reject::MASK), ", %i masked)"));
	}
	if (last.res.search.scored.size() > MAX_SHOWN) {
		last.res.search.scored.resize(MAX_SHOWN);
	}
	if (!last.isFound || order.isDryRun) {
		return nullptr;
	}

	CCircuitDef* def = res.def;
	const CTurretValue::SScored& pick = res.search.scored.front();
	const AIFloat3 spot(pick.cand.pos.x, pick.cand.pos.y, pick.cand.pos.z);
	if (order.isCrowdCheck && RefuseCrowdedLight(def, spot, order.caller)) {
		last.isFound = false;
		return nullptr;
	}
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	IBuilderTask* task = builderMgr->EnqueueTask(order.priority, def, spot, IBuilderTask::BuildType::DEFENCE,
			def->GetCostM(), 0.f /*shake*/, true, JOB_TIMEOUT);
	static_cast<CBDefenceTask*>(task)->SetPicker(order.creepLane, order.isAlly);
	static_cast<CBDefenceTask*>(task)->SetShortChoke(order.shortChoke);
	// Its footprint goes on the blocking map now: no other job (a picker's included) takes the spot meanwhile
	task->SetFacing(UNIT_FACING_SOUTH);
	task->SetBuildPos(spot);
	if (!order.IsCreep()) {  // the creep's waits in the queue for whoever takes it
		builderMgr->AssignTask(builder, task);
	}

	const CTurretValue::STerms& t = pick.terms;
	const float cost = std::max(def->GetCostM(), 1.f);
	char buf[512];
	snprintf(buf, sizeof(buf), ": %s at (%.0f, %.0f): T %.0f, A %.0f, E %.0f, C %.0f, S %.0f, B %.0f, height %.2f, front %.2f "
			"(enemy %.1f of %.1f), our building at %.0f, walk %.0f, base %.2f x cost, value %.2f x cost, "
			"view %.2f, %i of %i candidates, tier %i", def->GetDef()->GetName(), spot.x, spot.z, t.traffic, t.ally,
			t.enemy, t.choke, t.shortfall, t.bonus, 1.f + config.height * t.height, t.front, pick.cand.enemyInfl, res.search.frontNorm,
			GetNearestOurs(gather, spot), pick.cand.walk, t.base / cost, t.value / cost, t.view, res.search.tested,
			(int)last.grid.passed.size(), GetTier(def));
	say(who + buf + (IsBig(def) ? utils::float_to_string(GetCoverAt(spot), ", allied cover %.0f") : ""));
	return task;
}

bool CTurretPicker::IsStillWorth(const CBDefenceTask* task, CCircuitUnit* builder)
{
	CCircuitDef* def = task->GetBuildDef();
	const AIFloat3& spot = task->GetBuildPos();
	if ((def == nullptr) || !utils::is_valid(spot)) {
		return false;
	}
	SGather plain;  // the order's test (the creep's: its own rule)
	if (task->IsCreep() ? IsCreepThreatened(builder, spot) : IsThreatened(plain, builder, spot)) {
		circuit->DLOG("TURRET dropped on arrival: %s at (%.0f, %.0f), threat reached it", def->GetDef()->GetName(),
				spot.x, spot.z);
		return false;
	}
	// turret.same_radius: one of its type placed nearby meanwhile (an ally's, say), its own job left out
	if (const auto same = FindSameTurret(def, spot, task)) {
		circuit->DLOG("TURRET dropped on arrival: %s at (%.0f, %.0f), %s within %.0f at (%.0f, %.0f)",
				def->GetDef()->GetName(), spot.x, spot.z, same->whose, config.sameRadius, same->pos.x, same->pos.z);
		return false;
	}
	// Its own tower (queued at the spot) left out of the halving; A only if the order counted it
	SGather gather = Gather(spot, 0.f, GetRange(def), spot, true, {def});
	if (IsBig(def) && IsInEnemyArty(gather, spot)) {  // turret.big_arty_range: the frame would stand in its reach
		circuit->DLOG("TURRET dropped on arrival: %s at (%.0f, %.0f), enemy artillery reaches it", def->GetDef()->GetName(),
				spot.x, spot.z);
		return false;
	}
	gather.isAlly = task->IsAlly();
	GatherShort(gather, task->GetShortChoke());  // the choke's shortfall now
	const CTurretValue::SParams params = MakeParams(def);
	CTurretValue::SCandidate c = {{spot.x, circuit->GetTerrainManager()->GetHeightAt(spot.x, spot.z), spot.z}, 0.f, 0.f};
	c.bonus = GetForemostBonus(gather, spot);  // still past every turret that stands, its own left out
	// turret.arty, turret.silo: E alone; no F with one spot, so silo_max_front holds only the search
	const float base = CTurretValue::WorthOf(CTurretValue::Evaluate(c, MakeTargets(def, gather), params, 0.f,
			MakeClearFn(def)), params);
	if (base < KEEP_SHARE * params.minBase) {  // not at the order's line: a spot just over it doesn't flip
		circuit->DLOG("TURRET dropped on arrival: %s at (%.0f, %.0f), now at %.2f x cost", def->GetDef()->GetName(),
				spot.x, spot.z, base / std::max(def->GetCostM(), 1.f));
		return false;
	}
	return true;
}

std::vector<CCircuitDef*> CTurretPicker::GetDefs(const STurretOrder& order, const AIFloat3& centre) const
{
	const int frame = circuit->GetLastFrame();
	CCircuitDef* builderDef = order.builder->GetCircuitDef();
	std::vector<CCircuitDef*> list = order.defs;
	if (list.empty()) {
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		const bool isWater = circuit->GetTerrainManager()->IsDeepWaterAt(centre);
		for (CCircuitDef* def : isWater ? militaryMgr->GetWaterDefenders() : militaryMgr->GetLandDefenders()) {
			if (!def->IsRoleAA()) {
				list.push_back(def);
			}
		}
	}
	std::vector<CCircuitDef*> defs;
	for (CCircuitDef* def : list) {
		if ((def != nullptr) && (def->IsAttacker() || IsSilo(def)) && def->IsAvailable(frame) && builderDef->CanBuild(def)
			&& (std::find(defs.begin(), defs.end(), def) == defs.end()))
		{
			defs.push_back(def);
		}
	}
	return defs;
}

float CTurretPicker::CapChoke(float metal) const
{
	return (config.chokeCap > 0.f) ? std::min(metal, config.chokeCap) : metal;
}

float CTurretPicker::GetChokeShield(int choke) const
{
	const std::map<int, SChokeWorth>& worths = GetChokeWorths();
	const auto it = worths.find(choke);
	return (it == worths.end()) ? 0.f : CapChoke(it->second.shield);
}

float CTurretPicker::GetShieldShare(int choke) const
{
	const float ref = (config.chokeCap > 0.f) ? config.chokeCap : 1000.f;
	return std::min(GetChokeShield(choke) / ref, 1.f);
}

const std::map<int, CTurretPicker::SChokeWorth>& CTurretPicker::GetChokeWorths() const
{
	/*
	 * C before the cap, of the chokes on our current line and the enemy line, turret.choke each. A current line choke
	 * adds turret.choke_econ x our economy, split among the current line's chokes by the traffic through each (evenly
	 * with none): the routes to what we hold show which pass shuts it in. An enemy line choke adds turret.choke_enemy
	 * (a choke on both lines, both). None for a choke not settled since a rebuild or with enemy artillery on it, as
	 * choke defence waits. Once a frame
	 */
	const int frame = circuit->GetLastFrame();
	CChokeMap* chokeMap = circuit->GetChokeMap();
	// A graph rebuild (or a line update) within the frame bumps the version: the choke indices may have changed
	if ((frame == chokeWorthFrame) && (chokeMap->GetVersion() == chokeWorthVersion)) {
		return chokeWorths;
	}
	chokeWorthFrame = frame;
	chokeWorthVersion = chokeMap->GetVersion();
	std::map<int, SChokeWorth>& worth = chokeWorths;  // choke -> C before the cap
	worth.clear();
	if (!chokeMap->IsReady()) {
		return chokeWorths;
	}
	// turret.choke_econ: the cost of our and allied economy on our held ground (energy, pylons, factories; mexes
	// steer the traffic, which splits it among the chokes), as Gather sorts it into ECON
	float econ = 0.f;
	if (config.chokeEcon > 0.f) {
		const CEnergyGrid* energyGrid = circuit->GetEconomyManager()->GetEnergyGrid();
		for (const auto& kv : circuit->GetFriendlyUnits()) {
			const CCircuitDef* cdef = kv.second->GetCircuitDef();
			if ((cdef == nullptr) || cdef->IsMobile() || cdef->IsMobileBuilding() || cdef->IsMissileSilo()
				|| !(cdef->IsPylon() || energyGrid->IsEnergyDef(cdef->GetId()) || (cdef->IsBuilder() && !cdef->IsAssist())))
			{
				continue;
			}
			const AIFloat3& pos = kv.second->GetPos(frame);
			if (!utils::is_valid(pos)) {
				continue;
			}
			const int region = chokeMap->GetRegionAt(pos);
			if ((region != CRegionGraph::NO_REGION) && chokeMap->IsOurGround(region)) {
				econ += cdef->GetCostM();
			}
		}
	}
	const std::vector<CRegionGraph::SChoke>& chokes = chokeMap->GetGraph().GetChokes();
	auto isChoke = [&chokes](int c) { return (c >= 0) && (c < (int)chokes.size()); };
	auto isLive = [&](int c) {
		return isChoke(c) && chokeMap->IsChokeLive(c, frame);
	};
	std::vector<int> line;  // shared over all of it: a shelled pass's part isn't moved onto the others
	const std::vector<int>& current = chokeMap->GetCurrentLine();
	std::copy_if(current.begin(), current.end(), std::back_inserter(line), isChoke);
	const std::vector<float> shares = chokeMap->GetTrafficShares(line);
	for (size_t i = 0; i < line.size(); ++i) {
		if (isLive(line[i])) {
			const float share = config.chokeEcon * econ * shares[i];
			worth[line[i]] = {config.choke + share, share, 0.f};
		}
	}
	for (int c : chokeMap->GetEnemyLine()) {
		if (isLive(c)) {
			worth.emplace(c, SChokeWorth{config.choke, 0.f, 0.f}).first->second.metal += config.chokeEnemy;
		}
	}
	// turret.choke_shield: an enemy line choke shields the current line chokes behind it, those of the stretch of
	// ground between the lines (neither side's held ground) it opens onto. It adds this x their C (before the cap),
	// split among the enemy line chokes into that stretch by the traffic through each: the pass most of the enemy's
	// routes to that stretch come by shields the most. Not for a choke on both lines (no ground between)
	if ((config.chokeShield > 0.f) && !worth.empty()) {
		const CRegionGraph& graph = chokeMap->GetGraph();
		const std::vector<CRegionGraph::SRegion>& regions = graph.GetRegions();
		// The sides' ground as the lines take it (CChokeMap::UpdateLines): our side of the map before we hold any
		std::vector<bool> isOurs(regions.size(), false);
		for (int r : chokeMap->GetOurRegions()) {
			isOurs[r] = true;
		}
		auto isBetween = [&](int r) {
			return (r >= 0) && !isOurs[r] && !chokeMap->IsEnemyGround(r);
		};
		std::vector<int> stretchOf(regions.size(), -1);  // region -> its stretch, -1: held ground
		int stretchCount = 0;
		for (int r0 = 0; r0 < (int)regions.size(); ++r0) {
			if ((stretchOf[r0] >= 0) || !isBetween(r0)) {
				continue;
			}
			std::vector<int> open = {r0};
			stretchOf[r0] = stretchCount;
			while (!open.empty()) {
				const int r = open.back();
				open.pop_back();
				for (int k : regions[r].chokes) {
					const int o = (chokes[k].regionA == r) ? chokes[k].regionB : chokes[k].regionA;
					if (isBetween(o) && (stretchOf[o] < 0)) {
						stretchOf[o] = stretchCount;
						open.push_back(o);
					}
				}
			}
			++stretchCount;
		}
		auto stretchAt = [&](int c) {  // the stretch a line choke opens onto, -1: none (on both lines)
			const int a = stretchOf[chokes[c].regionA], b = stretchOf[chokes[c].regionB];
			return (a >= 0) ? a : b;
		};
		std::vector<float> behind(stretchCount, 0.f);  // the C of our line chokes onto each stretch
		std::vector<float> behindEcon(stretchCount, 0.f);  // our economy in it
		for (int c : line) {
			const auto it = worth.find(c);
			const int st = stretchAt(c);
			if ((it != worth.end()) && (st >= 0)) {
				behind[st] += it->second.metal;
				behindEcon[st] += it->second.econ;
			}
		}
		// The enemy line chokes onto each stretch, live or not: a shelled pass's part isn't moved onto the others
		std::vector<std::vector<int>> gates(stretchCount);
		for (int c : chokeMap->GetEnemyLine()) {
			const int st = isChoke(c) ? stretchAt(c) : -1;
			if ((st >= 0) && (behind[st] > 0.f)) {
				gates[st].push_back(c);
			}
		}
		for (int st = 0; st < stretchCount; ++st) {
			if (gates[st].empty()) {
				continue;
			}
			const std::vector<float> parts = chokeMap->GetTrafficShares(gates[st]);
			for (size_t i = 0; i < gates[st].size(); ++i) {
				const auto it = worth.find(gates[st][i]);
				if (it != worth.end()) {  // live
					it->second.shield = config.chokeShield * behind[st] * parts[i];
					it->second.shieldEcon = config.chokeShield * behindEcon[st] * parts[i];
				}
			}
		}
	}
	if (circuit->IsDebugLog() && (frame >= shieldLogFrame)) {
		shieldLogFrame = frame + SHIELD_LOG_FRAMES;
		for (const auto& [c, w] : worth) {
			if (w.shield > 0.f) {
				const AIFloat3 pos = chokeMap->GetCellPos(chokes[c].centre);
				circuit->DLOG("TURRET choke_shield: enemy line choke %i at (%.0f, %.0f) C %.0f + shield %.0f", chokes[c].id,
						pos.x, pos.z, CapChoke(w.metal), CapChoke(w.shield));
			}
		}
	}
	return chokeWorths;
}

/*
 * Everything a spot within radius of centre could count, and the buildings both influence rules read. Targets are
 * halved here for each tower (ours and allies', queued too) already covering them, skipTower's left out
 */
CTurretPicker::SGather CTurretPicker::Gather(const AIFloat3& centre, float radius, float maxRange,
		const AIFloat3& skipTower, bool isTraffic, const std::vector<CCircuitDef*>& defs) const
{
	const bool isArty = std::any_of(defs.begin(), defs.end(), [this](const CCircuitDef* d) { return IsArty(d); });
	const bool isSilo = std::any_of(defs.begin(), defs.end(), [this](const CCircuitDef* d) { return IsSilo(d); });
	const bool isBig = std::any_of(defs.begin(), defs.end(), [this](const CCircuitDef* d) { return IsBig(d); });
	SGather g;
	g.centre = centre;
	g.radius = radius;
	const float reach = radius + maxRange;
	const float sqReach = SQUARE(reach);
	const float sqInflReach = SQUARE(radius + inflRadius);
	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	const bool isChokeReady = chokeMap->IsReady();
	auto ground = [terrainMgr](const AIFloat3& p) {
		return CTurretValue::SPos{p.x, terrainMgr->GetHeightAt(p.x, p.z), p.z};
	};

	// T: the heaviest traffic cells within reach
	std::vector<CTurretValue::STarget> traffic;
	const CTrafficField& field = chokeMap->GetTraffic();
	// None while a spider or jumper type is a big part of the enemy's army: the threat graph walks them as kbots, and
	// their routes over cliffs aren't the turret's to cover
	if (isTraffic && isChokeReady && !field.IsEmpty() && (config.traffic > 0.f) && !chokeMap->IsCliffCrosserArmy()) {
		const int cellSize = field.GetCellSize();
		ForEachCellIn(field.GetWidth(), field.GetHeight(), cellSize, centre.x - reach, centre.z - reach,
				centre.x + reach, centre.z + reach, [&](int x, int z) {
			const AIFloat3 c((x + 0.5f) * cellSize, 0.f, (z + 0.5f) * cellSize);
			const float amount = field.GetAt(z * field.GetWidth() + x);
			if ((amount > 0.f) && (c.SqDistance2D(centre) <= sqReach)) {
				traffic.push_back({ground(c), amount, CTurretValue::Kind::TRAFFIC});
			}
		});
	}
	auto keepBest = [](std::vector<CTurretValue::STarget>& raws, size_t count) {
		std::stable_sort(raws.begin(), raws.end(), [](const CTurretValue::STarget& a, const CTurretValue::STarget& b) {
			return a.metal > b.metal;
		});
		if (raws.size() > count) {
			raws.resize(count);
		}
	};
	keepBest(traffic, MAX_TRAFFIC * 4);  // the line-of-fire tests of the halving only for those that may make it

	// A, and our buildings for the influence rule (armed or not, nanoframes too; constructors, Claw mines and missiles
	// left out). With turret.choke_econ, for C: the cost of our and allied economy on our held ground (energy, pylons,
	// factories; mexes steer the traffic, which splits it among the chokes)
	const bool isEcon = isChokeReady && (config.chokeEcon > 0.f);
	if ((config.foremost > 0.f) && isChokeReady) {
		g.enemyBases = chokeMap->GetEnemyBases();
	}
	const CEnergyGrid* energyGrid = circuit->GetEconomyManager()->GetEnergyGrid();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CCircuitDef* cdef = kv.second->GetCircuitDef();
		if ((cdef == nullptr) || cdef->IsMobile() || cdef->IsMobileBuilding()) {
			continue;
		}
		const AIFloat3& pos = kv.second->GetPos(frame);
		if (!utils::is_valid(pos)) {
			continue;
		}
		bool isEconHere = false;  // in the economy C splits among the current line chokes
		if (isEcon && !cdef->IsMissileSilo() && (cdef->IsPylon() || energyGrid->IsEnergyDef(cdef->GetId())
			|| (cdef->IsBuilder() && !cdef->IsAssist())))
		{
			const int region = chokeMap->GetRegionAt(pos);
			isEconHere = (region != CRegionGraph::NO_REGION) && chokeMap->IsOurGround(region);
		}
		if (!g.enemyBases.empty() && IsGroundGun(cdef)
			&& (!utils::is_valid(skipTower) || (pos.SqDistance2D(skipTower) > SQUARE(SQUARE_SIZE * 2))))
		{
			g.foremostSq = std::min(g.foremostSq, SqDistToBase(g, pos));
		}
		const float sqDist = pos.SqDistance2D(centre);
		if (sqDist <= sqInflReach) {
			g.ourBuildings.push_back(pos);
		}
		if (!cdef->IsAttacker() && (sqDist <= sqReach)) {
			const CTurretValue::Kind kind = isEconHere ? CTurretValue::Kind::ECON : CTurretValue::Kind::ALLY;
			g.raws.push_back({ground(pos), cdef->GetCostM(), kind});
		}
	}
	if (!g.enemyBases.empty() && !utils::is_valid(skipTower)) {  // and our turret jobs not started yet; on arrival
		// only those that stand, so a job queued ahead meanwhile doesn't drop this one after its walk
		circuit->GetBuilderManager()->ForEachQueuedTower([&](IBuilderTask* t) {
			if (IsGroundGun(t->GetBuildDef())) {
				g.foremostSq = std::min(g.foremostSq, SqDistToBase(g, t->GetTaskPos()));
			}
		});
	}

	// E: known enemy buildings seen lately. F reads every known enemy building
	for (const auto& kv : circuit->GetEnemyInfos()) {
		if (IsEnemyBuilding(kv.second, false) && (kv.second->GetPos().SqDistance2D(centre) <= sqInflReach)) {
			g.enemyBuildings.push_back(kv.second->GetPos());
		}
	}
	const std::vector<CTurretValue::STarget> enemies = GetEnemyTargets(centre, reach);
	g.raws.insert(g.raws.end(), enemies.begin(), enemies.end());
	if (isArty) {
		g.artyEnemies = GetEnemyTargets(centre, reach, EnemySet::KNOWN);
	}
	if (isSilo) {
		g.siloEnemies = GetEnemyTargets(centre, reach, EnemySet::SILO);
	}
	// turret.big_arty_range: known enemy artillery that reaches about the search, seen in the last 60 s
	if (isBig && (config.bigArtyRange > 0.f)) {
		for (const auto& kv : circuit->GetEnemyInfos()) {
			const CEnemyInfo* e = kv.second;
			const CCircuitDef* edef = e->GetCircuitDef();
			if ((edef == nullptr) || !edef->IsMobile() || edef->IsAbleToFly() || e->GetData()->IsFake()
				|| (edef->GetMaxRange() < config.bigArtyRange) || !e->IsRecentlySeen(frame, FRAMES_PER_SEC * 60))
			{
				continue;
			}
			const float artyReach = edef->GetMaxRange() + 100.f;
			if (e->GetPos().SqDistance2D(centre) <= SQUARE(radius + artyReach)) {
				g.enemyArty.push_back({e->GetPos(), SQUARE(artyReach)});
			}
		}
	}

	// C: each live choke of our current line or the enemy line in range, at its worth (GetChokeWorths). The cap holds
	// the base and the shield each: a choke maxed out by choke_enemy still ranks by what it shields
	if (isChokeReady) {
		const std::vector<CRegionGraph::SChoke>& chokes = chokeMap->GetGraph().GetChokes();
		for (const auto& [c, w] : GetChokeWorths()) {
			const AIFloat3 pos = chokeMap->GetCellPos(chokes[c].centre);
			if ((w.metal > 0.f) && (pos.SqDistance2D(centre) <= sqReach)) {
				const float base = CapChoke(w.metal);
				const float extra = CapChoke(w.shield);
				const float metal = base + extra;
				// Our economy in it, behind the shield too: A keeps only what is left over
				const float econ = base * w.econ / w.metal + ((w.shield > 0.f) ? extra * w.shieldEcon / w.shield : 0.f);
				g.raws.push_back({ground(pos), metal, CTurretValue::Kind::CHOKE, econ / metal});
			}
		}
	}
	// Halved for each tower that covers it already and hits it: an AA tower doesn't cover a mex, nor a Claw minefield or
	// a Big Bertha at home the field
	std::vector<CSpotScorer::STower> towers = circuit->GetMilitaryManager()->GetSpotScorer()->GetTowers();
	towers.erase(std::remove_if(towers.begin(), towers.end(), [&](const CSpotScorer::STower& t) {
		return (t.pos.SqDistance2D(centre) > SQUARE(reach + t.range))
			|| (utils::is_valid(skipTower) && (t.pos.SqDistance2D(skipTower) < SQUARE(SQUARE_SIZE * 2)));
	}), towers.end());
	const CSpotScorer* spotScorer = circuit->GetMilitaryManager()->GetSpotScorer();
	spotScorer->HalveCovered(traffic, towers);
	keepBest(traffic, MAX_TRAFFIC);
	spotScorer->HalveCovered(g.raws, towers);
	spotScorer->HalveCovered(g.artyEnemies, towers);
	spotScorer->HalveCovered(g.siloEnemies, towers);
	g.raws.insert(g.raws.end(), traffic.begin(), traffic.end());
	return g;
}

std::vector<CTurretValue::STarget> CTurretPicker::GetEnemyTargets(const AIFloat3& centre, float reach,
		EnemySet set) const
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	std::vector<CTurretValue::STarget> targets;
	// turret.silo: a target in range of a finished silo of our ally team is that one's, and counts nothing for the next.
	// Not of one being built: an abandoned frame (ZK frames don't decay) would take its targets for good
	std::vector<AIFloat3> silos;
	if (set == EnemySet::SILO) {
		const int frame = circuit->GetLastFrame();
		circuit->UpdateFriendlyUnits();
		for (const auto& kv : circuit->GetFriendlyUnits()) {
			if (IsSilo(kv.second->GetCircuitDef()) && !kv.second->GetUnit()->IsBeingBuilt()) {
				silos.push_back(kv.second->GetPos(frame));
			}
		}
	}
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* e = kv.second;
		const AIFloat3& pos = e->GetPos();
		if (!IsEnemyBuilding(e, set == EnemySet::FRESH) || (pos.SqDistance2D(centre) > SQUARE(reach))) {
			continue;
		}
		// turret.silo_target_cost, silo_target_health: what a missile is worth, or what one surely kills
		if ((set == EnemySet::SILO) && (e->GetCost() <= config.siloTargetCost)
			&& (e->GetCircuitDef()->GetHealth() >= config.siloTargetHealth))
		{
			continue;
		}
		if (std::any_of(silos.begin(), silos.end(), [&](const AIFloat3& s) {
			return s.SqDistance2D(pos) <= SQUARE(config.siloRange);
		})) {
			continue;
		}
		float amount = e->GetCost();
		if ((set == EnemySet::FRESH) && e->GetCircuitDef()->IsMex()) {
			const int spot = metalMgr->FindNearestSpot(pos);
			if (spot >= 0) {
				amount = metalMgr->GetSpots()[spot].income * config.horizon;
			}
		}
		targets.push_back({{pos.x, terrainMgr->GetHeightAt(pos.x, pos.z), pos.z}, amount, CTurretValue::Kind::ENEMY});
	}
	return targets;
}

CTurretPicker::SSpotShare CTurretPicker::GetSpotShare(CCircuitDef* def, const AIFloat3& centre, float radius) const
{
	// The scorer has its own traffic (the goal's approach) and E (choke.spot.enemy)
	const SGather gather = Gather(centre, radius, def->GetMaxRange(), -RgtVector, false, {});
	SSpotShare share;
	for (const CTurretValue::STarget& t : MakeTargets(def, gather)) {
		if (CTurretValue::IsProtected(t.kind) || (t.kind == CTurretValue::Kind::CHOKE)) {
			share.targets.push_back(t);
		}
	}
	share.enemyBuildings = gather.enemyBuildings;
	return share;
}

float CTurretPicker::GetEnemyInfl(const std::vector<AIFloat3>& enemyBuildings, const AIFloat3& pos) const
{
	float infl = 0.f;
	for (const AIFloat3& b : enemyBuildings) {
		const float d = b.distance2D(pos);
		if (d < inflRadius) {
			infl += 2.f * (1.f - d / inflRadius);
		}
	}
	return infl;
}

float CTurretPicker::TrafficMetal(float amount, float range, float weight) const
{
	// The traffic field carries the income across every cross-section of its routes: summed over the cells in range,
	// it counts each route once per cell length its range spans
	const float cellSize = std::max(circuit->GetChokeMap()->GetTraffic().GetCellSize(), 1);
	const float cellLengths = std::max(2.f * std::max(range, 1.f) / cellSize, 1.f);
	return amount * config.horizon / cellLengths * weight;
}

std::vector<CTurretValue::STarget> CTurretPicker::MakeTargets(CCircuitDef* def, const SGather& gather) const
{
	// Out of reach of every candidate (all within gather.radius of the centre): a protected target beyond
	// turret.protect_range x range of them, any other beyond range
	const float range = std::max(GetRange(def), 1.f);
	const float sqReach = SQUARE(gather.radius + range);
	const float sqProtectReach = SQUARE(gather.radius + range * config.protectRange);
	std::vector<CTurretValue::STarget> targets;
	// turret.arty: E from every known enemy building (ghosts too), at cost, in place of the others'; turret.silo: from
	// those a missile is for
	const bool isSilo = IsSilo(def);
	const bool isSweep = isSilo || IsArty(def);
	std::vector<const CTurretValue::STarget*> raws;
	for (const CTurretValue::STarget& r : gather.raws) {
		if (!isSweep || (r.kind != CTurretValue::Kind::ENEMY)) {
			raws.push_back(&r);
		}
	}
	if (isSweep) {
		for (const CTurretValue::STarget& r : isSilo ? gather.siloEnemies : gather.artyEnemies) {
			raws.push_back(&r);
		}
	}
	for (const CTurretValue::STarget* pr : raws) {
		const CTurretValue::STarget& r = *pr;
		const float sqDist = SQUARE(r.pos.x - gather.centre.x) + SQUARE(r.pos.z - gather.centre.z);
		if ((sqDist > (CTurretValue::IsProtected(r.kind) ? sqProtectReach : sqReach))
			|| (!isSilo && !CSpotScorer::IsHit(def, r.pos)))
		{
			continue;
		}
		float metal = 0.f;
		switch (r.kind) {
			case CTurretValue::Kind::TRAFFIC: metal = TrafficMetal(r.metal, range, config.traffic); break;
			case CTurretValue::Kind::ALLY:
			case CTurretValue::Kind::ECON: metal = gather.isAlly ? r.metal * config.ally : 0.f; break;
			case CTurretValue::Kind::ENEMY: metal = r.metal * config.enemy; break;
			case CTurretValue::Kind::CHOKE: metal = r.metal; break;
			case CTurretValue::Kind::SHORT: break;  // never a raw: added below
		}
		if (metal > 0.f) {
			targets.push_back({r.pos, metal, r.kind, r.econPart});
		}
	}
	// turret.heavy_short_value: S, a share of the def's cost by how much of the choke's shortfall its threat covers,
	// so a stronger def is worth more at a choke that needs it
	if ((gather.shortfall > 0.f) && (config.heavyShortValue > 0.f) && utils::is_valid(gather.shortPos)) {
		const CTurretValue::SPos pos = {gather.shortPos.x, gather.shortPos.y, gather.shortPos.z};
		if (CSpotScorer::IsHit(def, pos)) {
			const float share = std::min(def->GetThreat() / gather.shortfall, 1.f);
			targets.push_back({pos, share * def->GetCostM() * config.heavyShortValue, CTurretValue::Kind::SHORT});
		}
	}
	return targets;
}

CTurretPicker::SGrid CTurretPicker::MakeGrid(CCircuitUnit* builder, const SGather& gather) const
{
	SGrid grid;
	const int x0 = (int)std::floor((gather.centre.x - gather.radius) / CELL);
	const int x1 = (int)std::floor((gather.centre.x + gather.radius) / CELL);
	const int z0 = (int)std::floor((gather.centre.z - gather.radius) / CELL);
	const int z1 = (int)std::floor((gather.centre.z + gather.radius) / CELL);
	for (int gz = z0; gz <= z1; ++gz) {
		for (int gx = x0; gx <= x1; ++gx) {
			const float x = (gx + 0.5f) * CELL;
			const float z = (gz + 0.5f) * CELL;
			if ((x < 0.f) || (z < 0.f) || (x > CTerrainManager::GetTerrainWidth())
				|| (z > CTerrainManager::GetTerrainHeight()))
			{
				continue;
			}
			CTurretValue::SCandidate c;
			const Reject reject = MakeCandidate(builder, gather, x, z, c);
			++grid.counts[static_cast<int>(reject)];
			if (reject == Reject::NONE) {
				grid.passed.push_back(c);
			} else if (reject == Reject::INFLUENCE) {
				grid.outside.push_back(AIFloat3(x, 0.f, z));
			}
		}
	}
	return grid;
}

CTurretPicker::Reject CTurretPicker::MakeCandidate(CCircuitUnit* builder, const SGather& gather, float x, float z,
		CTurretValue::SCandidate& out) const
{
	AIFloat3 pos(x, 0.f, z);
	CTerrainManager::CorrectPosition(pos);
	if (pos.SqDistance2D(gather.centre) > SQUARE(gather.radius)) {
		return Reject::RADIUS;
	}
	if (circuit->GetMilitaryManager()->GetSpotScorer()->IsMasked(pos)) {
		return Reject::MASK;
	}
	if (circuit->GetChokeMap()->IsOnLane(pos)) {  // a narrow choke's path (choke.lane): our army walks it
		return Reject::LANE;
	}
	const float sqInfl = SQUARE(inflRadius);
	if (std::none_of(gather.ourBuildings.begin(), gather.ourBuildings.end(), [&](const AIFloat3& b) {
		return b.SqDistance2D(pos) <= sqInfl;
	})) {
		return Reject::INFLUENCE;
	}
	if (IsThreatened(gather, builder, pos)) {
		return Reject::THREAT;
	}
	if (!circuit->GetTerrainManager()->CanReachAt(builder, pos, builder->GetCircuitDef()->GetBuildDistance())) {
		return Reject::REACH;
	}
	FillCandidate(builder, gather, pos, out);
	return Reject::NONE;
}

CTurretPicker::Reject CTurretPicker::FinishCandidate(CCircuitDef* def, CCircuitUnit* builder, const SGather& gather,
		CTurretValue::SCandidate& c) const
{
	// Buildable there facing south, and open on the blocking map (lanes, queued jobs): on the build grid, at most a
	// block square away
	const AIFloat3 site = circuit->GetTerrainManager()->FindSiteAt(def, AIFloat3(c.pos.x, c.pos.y, c.pos.z),
			UNIT_FACING_SOUTH);
	if (!utils::is_valid(site)) {
		return Reject::SITE;
	}
	if (FindSame(gather.sames, def, site) != nullptr) {  // turret.same_radius
		return Reject::SAME;
	}
	// A grid consumer (Lucifer, Desolator, Cerberus); a big turret by turret.big_grid_pylons and big_grid_margin. A silo
	// needs no grid
	const bool isBig = IsBig(def);
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	if (!IsSilo(def) && !(isBig ? economyMgr->IsGridReachable(def, site, config.bigGridPylons, config.bigGridMargin)
		: economyMgr->IsGridReachable(def, site)))
	{
		return Reject::GRID;
	}
	if (isBig && IsInEnemyArty(gather, site)) {  // turret.big_arty_range
		return Reject::ARTY;
	}
	// turret.heavy_cover, turret.arty_cover, turret.silo_cover: none while allied cover is off (quota.attack_ally_cover
	// 0), as there is none to read
	const float needCover = IsHeavy(def) ? config.heavyCover : IsArty(def) ? config.arty.cover
			: IsSilo(def) ? config.silo.cover : 0.f;
	if ((needCover > 0.f) && circuit->GetMilitaryManager()->GetAllyCover()->IsOn() && (GetCoverAt(site) < needCover)) {
		return Reject::COVER;
	}
	if (!circuit->GetBuilderManager()->IsTurretJobSafe(builder, site)) {
		return Reject::UNSAFE;
	}
	FillCandidate(builder, gather, site, c);
	return Reject::NONE;
}

void CTurretPicker::FillCandidate(CCircuitUnit* builder, const SGather& gather, const AIFloat3& pos,
		CTurretValue::SCandidate& out) const
{
	out.pos = {pos.x, circuit->GetTerrainManager()->GetHeightAt(pos.x, pos.z), pos.z};
	out.enemyInfl = GetEnemyInfl(gather.enemyBuildings, pos);
	out.walk = builder->GetPos(circuit->GetLastFrame()).distance2D(pos);
	out.bonus = GetForemostBonus(gather, pos);
}

float CTurretPicker::SqDistToBase(const SGather& gather, const AIFloat3& pos)
{
	float minSq = std::numeric_limits<float>::max();
	for (const AIFloat3& b : gather.enemyBases) {
		minSq = std::min(minSq, b.SqDistance2D(pos));
	}
	return minSq;
}

float CTurretPicker::GetForemostBonus(const SGather& gather, const AIFloat3& pos) const
{
	return (!gather.enemyBases.empty() && (SqDistToBase(gather, pos) < gather.foremostSq)) ? config.foremost : 0.f;
}

CTurretPicker::SDefResult CTurretPicker::SearchDef(CCircuitDef* def, CCircuitUnit* builder, const SGather& gather,
		const std::vector<CTurretValue::SCandidate>& candidates) const
{
	SDefResult res;
	res.def = def;
	if (candidates.empty()) {
		return res;
	}
	const CSpotScorer* spotScorer = circuit->GetMilitaryManager()->GetSpotScorer();
	const std::vector<CTurretValue::STarget> targets = MakeTargets(def, gather);
	res.targetCount = static_cast<int>(std::count_if(targets.begin(), targets.end(), [](const CTurretValue::STarget& t) {
		return t.kind == CTurretValue::Kind::ENEMY;
	}));
	res.search = CTurretValue::Search(candidates, targets, MakeParams(def), MakeClearFn(def),
			[&](float x, float z, CTurretValue::SCandidate& out) {
				return (MakeCandidate(builder, gather, x, z, out) == Reject::NONE)
						&& (FinishCandidate(def, builder, gather, out) == Reject::NONE);
			},
			[&](CTurretValue::SCandidate& c) {
				const Reject reject = FinishCandidate(def, builder, gather, c);
				++res.counts[static_cast<int>(reject)];
				return reject == Reject::NONE;
			},
			IsSilo(def) ? nullptr : spotScorer->MakeViewFn(def));
	return res;
}

float CTurretPicker::GetRange(const CCircuitDef* def) const
{
	return IsSilo(def) ? config.siloRange : def->GetMaxRange();
}

CTurretValue::ClearFn CTurretPicker::MakeClearFn(const CCircuitDef* def) const
{
	if (IsSilo(def)) {
		return [](const CTurretValue::SPos&, const CTurretValue::SPos&) { return true; };
	}
	return circuit->GetMilitaryManager()->GetSpotScorer()->MakeClearFn(def);
}

CTurretValue::SParams CTurretPicker::MakeParams(CCircuitDef* def) const
{
	CTurretValue::SParams p;  // height_cap and travel at their defaults
	p.range = std::max(GetRange(def), 1.f);
	p.heightBonus = config.height;
	p.front = config.front;
	p.view = config.view;
	p.chokeDepth = config.chokeDepth;
	p.protect = config.protectRange;
	// turret.heavy_min_value; turret.arty_min_value and silo_min_value, held to E alone; for these two the rear ranks
	// higher, and for a silo F is held to silo_max_front
	const bool isSilo = IsSilo(def);
	const bool isSweep = isSilo || IsArty(def);
	const float kindMin = IsHeavy(def) ? config.heavyMinValue : isSilo ? config.silo.minValue
			: isSweep ? config.arty.minValue : -1.f;
	p.minBase = ((kindMin >= 0.f) ? kindMin : config.minValue) * def->GetCostM();
	p.isEnemyWorth = isSweep;
	p.isBackLean = isSweep;
	p.maxFront = isSilo ? config.siloMaxFront : 1.f;
	p.refineStep = CELL * 0.25f;
	return p;
}

void CTurretPicker::GatherShort(SGather& gather, int chokeId) const
{
	if ((chokeId < 0) || (config.heavyShortValue <= 0.f)) {
		return;
	}
	CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		return;
	}
	const CRegionGraph& graph = chokeMap->GetGraph();
	const int c = graph.FindChoke(chokeId);
	if (c < 0) {
		return;
	}
	for (const CFrontline::SFront& f : circuit->GetMilitaryManager()->GetFrontline()->GetFront()) {
		if (f.chokeId == chokeId) {
			gather.shortPos = chokeMap->GetCellPos(graph.GetChokes()[c].centre);
			gather.shortfall = std::max(f.GetShortfall(), 0.f);
			return;
		}
	}
}

bool CTurretPicker::IsHeavy(const CCircuitDef* def) const
{
	// By id: an ally unit's def is its ally team authority's object, not ours (CAllyTeam::UpdateFriendlyUnits)
	return (def != nullptr) && std::any_of(config.heavy.begin(), config.heavy.end(), [def](const CCircuitDef* d) {
		return d->GetId() == def->GetId();
	});
}

bool CTurretPicker::IsInEnemyArty(const SGather& gather, const AIFloat3& pos) const
{
	return std::any_of(gather.enemyArty.begin(), gather.enemyArty.end(), [&pos](const auto& a) {
		return a.first.SqDistance2D(pos) <= a.second;
	});
}

bool CTurretPicker::CanSweepBeWorth(const AIFloat3& centre, const std::vector<CCircuitDef*>& defs,
		float& outRatio) const
{
	outRatio = 0.f;
	float reach = 0.f;
	float need = std::numeric_limits<float>::max();
	for (CCircuitDef* def : defs) {
		reach = std::max(reach, GetRange(def));
		need = std::min(need, MakeParams(def).minBase);
	}
	if (defs.empty() || (need <= 0.f)) {
		outRatio = 1.f;
		return !defs.empty();
	}
	// Candidates lie within turret.radius of centre; a cell more for the corner pass and the site search
	reach += config.radius + CELL;
	const std::vector<CTurretValue::STarget> targets = GetEnemyTargets(centre, reach,
			IsSilo(defs.front()) ? EnemySet::SILO : EnemySet::KNOWN);  // one sweep's defs: of one kind
	float metal = 0.f;
	for (const CTurretValue::STarget& t : targets) {
		metal += t.metal * config.enemy;  // as MakeTargets weighs E
	}
	outRatio = metal / need;
	if (metal < need) {
		return false;
	}
	// The same per cell of the search's grid (MakeGrid): what a spot in it could have in range, from its centre with the
	// range a cell longer, as a spot is well within a cell of it
	const float sqRange = SQUARE(reach - config.radius);
	const float sqRadius = SQUARE(config.radius + CELL);
	float best = 0.f;
	const int x0 = (int)std::floor((centre.x - config.radius) / CELL);
	const int x1 = (int)std::floor((centre.x + config.radius) / CELL);
	const int z0 = (int)std::floor((centre.z - config.radius) / CELL);
	const int z1 = (int)std::floor((centre.z + config.radius) / CELL);
	for (int gz = z0; gz <= z1; ++gz) {
		for (int gx = x0; gx <= x1; ++gx) {
			const float x = (gx + 0.5f) * CELL;
			const float z = (gz + 0.5f) * CELL;
			if (SQUARE(x - centre.x) + SQUARE(z - centre.z) > sqRadius) {
				continue;
			}
			float inRange = 0.f;
			for (const CTurretValue::STarget& t : targets) {
				if (SQUARE(x - t.pos.x) + SQUARE(z - t.pos.z) <= sqRange) {
					inRange += t.metal * config.enemy;
				}
			}
			if (inRange >= need) {
				return true;
			}
			best = std::max(best, inRange);
		}
	}
	outRatio = best / need;
	return false;
}

bool CTurretPicker::IsArty(const CCircuitDef* def) const
{
	return (def != nullptr) && std::any_of(config.arty.defs.begin(), config.arty.defs.end(), [def](const CCircuitDef* d) {
		return d->GetId() == def->GetId();
	});
}

bool CTurretPicker::IsSilo(const CCircuitDef* def) const
{
	return (def != nullptr) && std::any_of(config.silo.defs.begin(), config.silo.defs.end(), [def](const CCircuitDef* d) {
		return d->GetId() == def->GetId();
	});
}

float CTurretPicker::GetCoverAt(const AIFloat3& pos) const
{
	return circuit->GetMilitaryManager()->GetAllyCover()->GetCoverAt(pos, {nullptr, nullptr, 1.f}).GetSum();
}

float CTurretPicker::GetNearestOurs(const SGather& gather, const AIFloat3& pos) const
{
	float minSq = std::numeric_limits<float>::max();
	for (const AIFloat3& b : gather.ourBuildings) {
		minSq = std::min(minSq, b.SqDistance2D(pos));
	}
	return gather.ourBuildings.empty() ? -1.f : std::sqrt(minSq);
}

bool CTurretPicker::IsCreepThreatened(CCircuitUnit* builder, const AIFloat3& pos) const
{
	SGather guns;
	guns.centre = pos;
	guns.radius = 0.f;
	GatherGuns(guns);
	return IsThreatened(guns, builder, pos);
}

bool CTurretPicker::IsThreatened(const SGather& gather, CCircuitUnit* builder, const AIFloat3& pos) const
{
	const float threat = circuit->GetThreatMap()->GetThreatAt(builder, pos);
	if (!gather.isCreep) {
		return threat > THREAT_MIN;
	}
	// The creep: out of every known enemy static's range + creep_margin; mobiles' threat only where our guns covering
	// the spot outweigh it, so a raider passing doesn't stall the step
	auto isIn = [&pos](const SGun& g) { return g.pos.SqDistance2D(pos) <= g.sqReach; };
	if (std::any_of(gather.enemyGuns.begin(), gather.enemyGuns.end(), isIn)) {
		return true;
	}
	float cover = 0.f;
	for (const SGun& g : gather.ourGuns) {
		cover += isIn(g) ? g.power : 0.f;
	}
	return (threat > THREAT_MIN) && (threat > cover);
}

void CTurretPicker::GatherGuns(SGather& gather) const
{
	// Statics that hit ground (IsDefence: not a Bertha, a Claw mine or a missile), any whose reach may touch the
	// radius. Enemy ones as known (until seen dead), at their land range + creep_margin; ours and allies' finished
	gather.isCreep = true;
	const int frame = circuit->GetLastFrame();
	auto add = [&gather](std::vector<SGun>& out, const AIFloat3& pos, float reach, float power) {
		if (pos.SqDistance2D(gather.centre) <= SQUARE(gather.radius + reach)) {
			out.push_back({pos, SQUARE(reach), power});
		}
	};
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CCircuitDef* edef = kv.second->GetCircuitDef();
		if (IsEnemyBuilding(kv.second, false) && IsGroundGun(edef)) {
			add(gather.enemyGuns, kv.second->GetPos(),
					edef->GetMaxRange(CCircuitDef::RangeType::LAND) + config.creepMargin, edef->GetPower());
		}
	}
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CCircuitDef* cdef = kv.second->GetCircuitDef();
		if (IsGroundGun(cdef) && !kv.second->GetUnit()->IsBeingBuilt()) {
			add(gather.ourGuns, kv.second->GetPos(frame), cdef->GetMaxRange(CCircuitDef::RangeType::LAND),
					cdef->GetPower());
		}
	}
}

} // namespace circuit
