/*
 * NapalmZones.h
 *
 *  Burning ground (Firewalker, Inferno missile) that Zero-K's weapon_area_damage gadget reports to native AIs:
 *  low-health units path around it and, out of combat, walk out of it.
 */

#ifndef SRC_CIRCUIT_MAP_NAPALMZONES_H_
#define SRC_CIRCUIT_MAP_NAPALMZONES_H_

#include "AIFloat3.h"

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Json {
class Value;
}

namespace circuit {

class CCircuitAI;
class CCircuitUnit;
class IUnitTask;

class CNapalmZones {
public:
	CNapalmZones(CCircuitAI* circuit, const Json::Value& root);
	~CNapalmZones();

	bool IsOn() const { return maxHealth > 0.f; }

	// The part after "AREA_DAMAGE:": "<weaponDefName>:x,y,z,radius,endFrame,strength". False when malformed
	bool AddZone(const char* data);

	void Update();  // every UPDATE_FRAMES: expiry, walk-outs, releases

	// A hit by anything but a reported napalm weapon puts the unit in combat for a few seconds (walk-outs wait)
	void OnUnitDamaged(CCircuitUnit* unit, int weaponId, float damage, bool isFriendlyFire);
	// True: swallow the idle (the unit waits outside the fire, its task resumes on release)
	bool OnUnitIdle(CCircuitUnit* unit);

	// Extra move cost per path cell (CPathFinder::FillMapData) for a unit that avoids burning ground; nullptr when none
	std::shared_ptr<const std::vector<float>> GetPathCost(CCircuitUnit* unit) const;

	// pos within a zone's radius + extra (main thread)
	bool IsInZone(const springai::AIFloat3& pos, float extra) const;

private:
	struct SZone {
		springai::AIFloat3 pos;
		float radius;
		int endFrame;
		float strength;
		int weaponId;
	};
	struct SHold {
		IUnitTask* task;  // the task the unit had when it was moved out; another task ends the hold
		springai::AIFloat3 exitPos;
		int moveFrame;  // last walk-out order
		int startFrame;
		bool isArrived;  // an idle was swallowed: the release sends one
	};
	struct SEscapes {
		int count;
		int untilFrame;  // the zones it fled burn out
	};

	bool IsAvoider(CCircuitUnit* unit) const;  // mobile, not air, health under max_health
	bool IsInCombat(CCircuitUnit* unit, int frame) const;
	// The builder's job can't be done from outside the fire
	bool IsJobInZone(CCircuitUnit* unit) const;
	bool IsWaiting(CCircuitUnit* unit, int frame) const;
	int GetZonesEnd(const springai::AIFloat3& pos, float extra) const;
	bool FindExit(CCircuitUnit* unit, const springai::AIFloat3& pos, float extra, springai::AIFloat3& outPos) const;
	void Escape(CCircuitUnit* unit, const springai::AIFloat3& pos, float extra, int frame);
	void Release(CCircuitUnit* unit, const char* reason);
	int FindWeaponId(const std::string& name);
	void RebuildPathCost();

	CCircuitAI* circuit;
	float maxHealth;  // napalm.max_health: units below this health avoid burning ground; <= 0 turns it off
	float margin;     // napalm.margin: elmos kept from a zone's edge (plus the unit's radius)
	float pathCost;   // napalm.path_cost: extra cost of a burning path cell

	std::vector<SZone> zones;
	std::shared_ptr<const std::vector<float>> pathCostLayer;  // nullptr: no zone
	std::map<int, SHold> holds;  // unit id
	std::unordered_map<int, SEscapes> escapes;  // unit id
	std::unordered_map<int, int> combatFrames;  // unit id: last hit by a weapon other than napalm
	std::unordered_map<std::string, int> weaponIds;  // reported weapon names
	std::unordered_set<int> napalmWeapons;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MAP_NAPALMZONES_H_
