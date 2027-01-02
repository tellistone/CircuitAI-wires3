/*
 * AllyTeam.h
 *
 *  Created on: Apr 7, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_SETUP_ALLYTEAM_H_
#define SRC_CIRCUIT_SETUP_ALLYTEAM_H_

#include "unit/enemy/EnemyManager.h"
#include "unit/CircuitWDef.h"
#include "util/math/QuadField.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <memory>
#include <array>
#include <map>
#include <unordered_set>
#include <vector>

namespace springai {
	class AIFloat3;
	class Unit;
}

namespace circuit {

class CCircuitAI;
class CAllyUnit;
class CMapManager;
class CMetalManager;
class CEnergyGrid;
class CChokeMap;
class CDefenceMatrix;
class CPathFinder;
class CFactoryData;
class CStrategyGrid;
class CEnemyRoutes;
struct STerrainMapArea;

class CAllyTeam {
public:
	using Id = int;
	using AllyUnits = std::map<ICoreUnit::Id, CAllyUnit*>;
	using TeamIds = std::unordered_set<Id>;
	union SBox {
		SBox() : edge{0.f, 0.f, 0.f, 0.f} {}
		struct {
			float bottom;
			float left;
			float right;
			float top;
		};
		float edge[4];

		bool ContainsPoint(const springai::AIFloat3& point) const;
	};
	struct SClusterTeam {
		SClusterTeam(int tid, unsigned cnt = 0) : teamId(tid), count(cnt) {}
		int teamId;  // cluster leader
		unsigned count;  // number of commanders
	};
	// FIXME: DEBUG
//	struct SAreaTeam {
//		SAreaTeam(int tid) : teamId(tid) {}
//		int teamId;  // area leader
//	};
	// FIXME: DEBUG

public:
	CAllyTeam(const TeamIds& tids, const SBox& sb);
	virtual ~CAllyTeam();

	int GetSize() const { return teamIds.size(); }
	int GetAliveSize() const { return GetSize() - resignSize; }
	const TeamIds& GetTeamIds() const { return teamIds; }
	const SBox& GetStartBox() const { return startBox; }

	void Init(CCircuitAI* circuit, float decloakRadius);
	void Release();
	// The types of an AI that leaves: allies may still point at them (an allied building's, a target's, a fake's), so they
	// live as long as the team
	void KeepDefs(std::vector<CCircuitDef>&& defs, std::vector<CWeaponDef>&& weaponDefs);

	void ForceUpdateFriendlyUnits();
	void UpdateFriendlyUnits();
	CAllyUnit* GetFriendlyUnit(ICoreUnit::Id unitId) const;
	const AllyUnits& GetFriendlyUnits() const { return friendlyUnits; }

	const std::vector<ICoreUnit::Id>& GetEnemyGarbage() const { return enemyManager->GetGarbage(); }
	bool EnemyInLOS(CEnemyUnit* data, CCircuitAI* ai);
	std::pair<CEnemyUnit*, bool> RegisterEnemyUnit(ICoreUnit::Id unitId, bool isInLOS, CCircuitAI* ai);
	CEnemyUnit* RegisterEnemyUnit(springai::Unit* e, CCircuitAI* ai);
	void UnregisterEnemyUnit(CEnemyUnit* data, CCircuitAI* ai);

	void RegisterEnemyFake(CCircuitDef* cdef, const springai::AIFloat3& pos, int timeout);
	void UnregisterEnemyFake(CEnemyFake* data);

	void EnemyEnterLOS(CEnemyUnit* enemy, CCircuitAI* ai);
	void EnemyLeaveLOS(CEnemyUnit* enemy, CCircuitAI* ai);
	void EnemyEnterRadar(CEnemyUnit* enemy, CCircuitAI* ai);
	void EnemyLeaveRadar(CEnemyUnit* enemy, CCircuitAI* ai);
	void EnemyDestroyed(CEnemyUnit* enemy, CCircuitAI* ai);

	void Update(CCircuitAI* ai);
	void EnqueueUpdate();

	bool IsEnemyOrFakeIn(const springai::AIFloat3& startPos, const springai::AIFloat3& dir, float length,
			const springai::AIFloat3& enemyPos, float radius, const std::set<CCircuitDef::Id>& unitDefIds);

	const std::shared_ptr<CMapManager>&    GetMapManager()    { return mapManager; }
	const std::shared_ptr<CEnemyManager>&  GetEnemyManager()  { return enemyManager; }
	const std::shared_ptr<CMetalManager>&  GetMetalManager()  { return metalManager; }
	const std::shared_ptr<CEnergyGrid>&    GetEnergyGrid()    { return energyGrid; }
	const std::shared_ptr<CChokeMap>&      GetChokeMap()      { return chokeMap; }
	const std::shared_ptr<CDefenceMatrix>& GetDefenceMatrix() { return defence; }
	const std::shared_ptr<CPathFinder>&    GetPathfinder()    { return pathfinder; }
	const std::shared_ptr<CFactoryData>&   GetFactoryData()   { return factoryData; }

	// Escalation (CBuilderManager::UpdateEscalation): an allied AI holds a job of this kind (0 superweapon, 1 singu),
	// placed or not, so the others don't start one too before its frame shows. Its owner refreshes the claim
	bool IsEscalationClaimed(int kind, int frame, int aiId) const {
		const SEscClaim& c = escClaims[kind];
		return (c.aiId >= 0) && (c.aiId != aiId) && (frame < c.untilFrame);
	}
	void ClaimEscalation(int kind, int frame, int untilFrame, int aiId) {
		SEscClaim& c = escClaims[kind];
		if ((c.aiId == aiId) || (c.aiId < 0) || (frame >= c.untilFrame)) {
			c = {untilFrame, aiId};  // ours, free, or the other one's lapsed
		}
	}
	void ReleaseEscalation(int kind, int aiId) {
		if (escClaims[kind].aiId == aiId) {
			escClaims[kind] = {};
		}
	}
	// turret.heavy, turret.arty, turret.silo (CBuilderManager::HoldBigTurret): an AI holds a job of the kind, placed or
	// not, so the ally team waits until it is done or dropped and the claim runs out (aiId -1: anyone's claim, the asker's own
	// included). Its owner refreshes the claim
	enum class BigKind: int {HEAVY = 0, ARTY, SILO, _SIZE_};
	bool IsBigClaimed(BigKind kind, int frame, int aiId) const {
		const SEscClaim& c = bigClaims[static_cast<int>(kind)];
		return (c.aiId >= 0) && (c.aiId != aiId) && (frame < c.untilFrame);
	}
	void ClaimBig(BigKind kind, int frame, int untilFrame, int aiId) {
		SEscClaim& c = bigClaims[static_cast<int>(kind)];
		if ((c.aiId == aiId) || (c.aiId < 0) || (frame >= c.untilFrame)) {
			c = {untilFrame, aiId};
		}
	}
	/*
	 * quota.strategy (CStrategy): each CircuitAI's live commitments, which its allies' controllers count (their units
	 * as no one's value; for allies with a higher AI id, their groups at their objective from their arrival and their
	 * clusters as answered), and the strategic grids, one per movement type for the whole ally team
	 */
	struct SStrategyCommit {
		springai::AIFloat3 pos;  // the objective
		int arriveFrame;
		float strength;
	};
	struct SStrategyBoard {
		int frame = -1;  // when it was posted
		std::vector<SStrategyCommit> commits;
		std::vector<springai::AIFloat3> covered;  // the value clusters its commitments cover, reach or strike
		std::unordered_set<ICoreUnit::Id> unitIds;  // the units of its committed groups
	};
	void SetStrategyBoard(int aiId, SStrategyBoard&& board) { strategyBoards[aiId] = std::move(board); }
	const std::map<int, SStrategyBoard>& GetStrategyBoards() const { return strategyBoards; }
	std::map<int, std::shared_ptr<const CStrategyGrid>>& GetStrategyGrids() { return strategyGrids; }
	const std::shared_ptr<CEnemyRoutes>& GetEnemyRoutes() const { return enemyRoutes; }
	void SetEnemyRoutes(const std::shared_ptr<CEnemyRoutes>& routes) { enemyRoutes = routes; }

	// Escalation: a terraunit has been seen this game by any of our CircuitAIs (terraform stays on the map)
	bool IsTerraSeen() const { return isTerraSeen; }
	void SetTerraSeen() { isTerraSeen = true; }

	void OccupyCluster(int clusterId, int teamId);
	SClusterTeam GetClusterTeam(int clusterId);
	// FIXME: DEBUG
//	void OccupyArea(STerrainMapArea* area, int teamId);
//	SAreaTeam GetAreaTeam(STerrainMapArea* area);
	// FIXME: DEBUG

private:
	void DelegateAuthority(CCircuitAI* curOwner);

	CCircuitAI* circuit;  // authority
	TeamIds teamIds;
	SBox startBox;

	int initCount;
	int resignSize;
	int lastUpdate;
	AllyUnits friendlyUnits;  // owner
	CQuadField quadField;

	struct SEscClaim {
		int untilFrame = -1;
		int aiId = -1;
	};
	std::array<SEscClaim, ESC_KINDS> escClaims;
	std::array<SEscClaim, static_cast<int>(BigKind::_SIZE_)> bigClaims;  // turret.heavy, turret.arty, turret.silo (by BigKind)
	bool isTerraSeen = false;
	std::map<int, SStrategyBoard> strategyBoards;  // by skirmish AI id
	std::map<int, std::shared_ptr<const CStrategyGrid>> strategyGrids;  // by movement type
	std::vector<std::pair<std::vector<CCircuitDef>, std::vector<CWeaponDef>>> keptDefs;  // KeepDefs
	std::shared_ptr<CEnemyRoutes> enemyRoutes;  // the last arrival map's; nullptr: none yet

	std::map<int, SClusterTeam> occupants;  // Cluster owner on start. clusterId: SClusterTeam
	// FIXME: DEBUG
//	std::map<STerrainMapArea*, SAreaTeam> habitants;  // Area habitants on start.
	// FIXME: DEBUG

	std::shared_ptr<CMapManager> mapManager;
	std::shared_ptr<CMetalManager> metalManager;
	std::shared_ptr<CEnergyGrid> energyGrid;
	std::shared_ptr<CChokeMap> chokeMap;
	std::shared_ptr<CDefenceMatrix> defence;
	std::shared_ptr<CPathFinder> pathfinder;
	std::shared_ptr<CFactoryData> factoryData;

	std::shared_ptr<CEnemyManager> enemyManager;

	int uEnemyMark;
};

} // namespace circuit

#endif // SRC_CIRCUIT_SETUP_ALLYTEAM_H_
