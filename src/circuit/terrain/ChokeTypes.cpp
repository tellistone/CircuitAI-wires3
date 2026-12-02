/*
 * ChokeTypes.cpp
 *
 *  Created on: Nov 11, 2026
 *      Author: Claude
 */

// CChokeMap: the enemy's movement types (the type set), their army shares, and where their traffic starts

#include "terrain/ChokeMap.h"
#include "setup/SetupData.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/CircuitDef.h"
#include "CircuitAI.h"
#include "util/GameAttribute.h"
#include "util/Point.h"
#include "util/Utils.h"

#include "spring/SpringCallback.h"
#include "spring/SpringMap.h"

#include "Log.h"

#include "Unit.h"
#include "UnitDef.h"

#include <algorithm>
#include <numeric>

namespace circuit {

using namespace springai;

#define OPENING_FRAMES	(FRAMES_PER_SEC * 300)  // the opening default holds at most this long
#define LEAVE_FRAMES	(FRAMES_PER_SEC * 300)  // a type leaves 5 minutes after it, or a factory for it, was last seen
#define ARTY_FRAMES		(FRAMES_PER_SEC * 300)  // artillery seen near a choke blocks new towers there this long
#define COST_HALF_LIFE	(FRAMES_PER_SEC * 180.f)  // an unseen enemy's cost fades by half every 3 minutes
#define SHARE_PRIOR		300.f  // metal: shares start equal, and early sightings don't swing them
#define GUESS_HALF		(SQUARE_SIZE * 32.f)  // half the side of a guessed box around a start position

CChokeMap::MoveKey CChokeMap::KeyOf(const CCircuitDef* cdef)
{
	const bool isJumper = cdef->IsAbleToJump() && (cdef->GetJumpRange() > 0.f);
	return cdef->GetMobileId() * 2 + (isJumper ? 1 : 0);
}

int CChokeMap::ClassOf(const CCircuitDef* cdef) const
{
	// Every Zero-K commander is amphibious: counting them would open every water lane from the first frame
	if ((cdef == nullptr) || cdef->IsRoleComm() || cdef->IsEnemyRoleAny(CCircuitDef::GetMask(ROLE_TYPE(COMM)))) {
		return -1;
	}
	return GetWalkClass(cdef);
}

int CChokeMap::GetWalkClass(const CCircuitDef* cdef) const
{
	if (!cdef->IsMobile() || cdef->IsAbleToFly() || (cdef->GetMobileId() < 0)) {
		return -1;
	}
	const MoveKey key = KeyOf(cdef);
	auto it = std::lower_bound(moveClasses.begin(), moveClasses.end(), key, [](const SMoveClass& mc, MoveKey k) {
		return mc.key < k;
	});
	return ((it != moveClasses.end()) && (it->key == key)) ? int(it - moveClasses.begin()) : -1;
}

/*
 * The opening default set: walkers, tanks and amphibious bots, and hovers too when the map has water. Spiders and
 * jumpers join once seen. Only the vehicles gate until an enemy army is seen (UpdateGating)
 */
void CChokeMap::InitTypeSet()
{
	typeStates.assign(moveClasses.size(), STypeState());
	const bool isWet = circuit->GetTerrainManager()->GetPercentLand() < 90.f;
	for (size_t c = 0; c < moveClasses.size(); ++c) {
		const MoveKind kind = moveClasses[c].kind;
		STypeState& ts = typeStates[c];
		ts.isInSet = (kind == MoveKind::GROUND) || (kind == MoveKind::AMPHIBIOUS) || ((kind == MoveKind::HOVER) && isWet);
		ts.isDefault = ts.isInSet;
	}
	UpdateGating(UpdateShares());
}

/*
 * Map sides and traffic sources from the start boxes: ours, and a source group for every other box. A box covering
 * over half the map counts as none. With no other boxes, one guessed group: squares at the mirrors of our start
 * (point, left to right, top to bottom) a quarter of the map's diagonal or more from it. Called again until our start
 * is known, while no enemy factory is
 */
void CChokeMap::InitSources()
{
	CMap* map = circuit->GetMap();
	const float mapW = map->GetWidth() * SQUARE_SIZE;
	const float mapH = map->GetHeight() * SQUARE_SIZE;
	auto toRect = [](const CAllyTeam::SBox& b) {
		return SRect{b.left, std::min(b.top, b.bottom), b.right, std::max(b.top, b.bottom)};
	};
	auto isValid = [mapW, mapH](const SRect& r) {
		const float area = (r.x1 - r.x0) * (r.z1 - r.z0);
		return (area > SQUARE(SQUARE_SIZE * 8)) && (area <= 0.5f * mapW * mapH);
	};
	auto square = [](const AIFloat3& p) {
		return SRect{p.x - GUESS_HALF, p.z - GUESS_HALF, p.x + GUESS_HALF, p.z + GUESS_HALF};
	};
	auto isBox = [](const CAllyTeam::SBox& a, const CAllyTeam::SBox& b) {
		return (a.left == b.left) && (a.right == b.right) && (a.top == b.top) && (a.bottom == b.bottom);
	};
	const AIFloat3& start = circuit->GetSetupManager()->GetBasePos();
	isStartKnown = utils::is_valid(start);

	ourBoxes.clear();
	const CAllyTeam::SBox& ourBox = circuit->GetAllyTeam()->GetStartBox();
	const SRect ours = toRect(ourBox);
	if (isValid(ours)) {
		ourBoxes.push_back(ours);
	} else if (isStartKnown) {
		ourBoxes.push_back(square(start));
	}

	sourceGroups.clear();
	for (const auto& kv : circuit->GetGameAttribute()->GetSetupData().GetBoxes()) {
		if (!isBox(kv.second, ourBox) && isValid(toRect(kv.second))) {
			SSourceGroup group;
			group.boxes.push_back(toRect(kv.second));
			sourceGroups.push_back(group);
		}
	}
	if (sourceGroups.empty() && isStartKnown) {
		// A mirror near our own start (ours is near the middle of an edge) isn't where an enemy starts
		SSourceGroup group;
		group.isGuess = true;
		const float minSq = SQUARE(0.25f) * (mapW * mapW + mapH * mapH);
		for (const AIFloat3& mirror : {AIFloat3(mapW - start.x, 0.f, mapH - start.z), AIFloat3(mapW - start.x, 0.f, start.z),
			AIFloat3(start.x, 0.f, mapH - start.z)})
		{
			if (mirror.SqDistance2D(start) >= minSq) {
				group.boxes.push_back(square(mirror));
			}
		}
		if (!group.boxes.empty()) {
			sourceGroups.push_back(group);
		}
	}

	// Enemy ally teams in the start script: when each has a factory located, boxes with none are unused
	const CSetupData& setupData = circuit->GetGameAttribute()->GetSetupData();
	enemyAllyCount = 0;
	for (int i = 0; i < setupData.GetAllyTeamCount(); ++i) {
		if ((i != circuit->GetAllyTeamId()) && (setupData.GetAllyTeam(i)->GetSize() > 0)) {
			++enemyAllyCount;
		}
	}
	enemyAllyCount = std::max(enemyAllyCount, 1);
}

/*
 * Every 5 s: enemy factories (and the types they build), sightings of each type, its faded army cost, and artillery
 * near chokes
 */
void CChokeMap::ScanEnemies()
{
	const int frame = circuit->GetLastFrame();
	CEnemyManager* enemyMgr = circuit->GetEnemyManager();
	const CEnemyManager::EnemyUnits& enemies = enemyMgr->GetEnemyUnits();

	// Factories seen dead, or forgotten because their spot was seen empty. A live one keeps its types fresh
	for (auto it = factories.begin(); it != factories.end();) {
		auto ie = enemies.find(it->first);
		const bool isGone = (ie == enemies.end()) || ie->second->IsDead();
		for (int c : it->second) {
			if (isGone) {
				typeStates[c].factories.erase(it->first);
			} else {
				typeStates[c].lastSeen = frame;
			}
		}
		it = isGone ? factories.erase(it) : std::next(it);
	}
	for (auto it = artySeen.begin(); it != artySeen.end();) {
		it = (frame >= it->second + ARTY_FRAMES) ? artySeen.erase(it) : std::next(it);
	}

	for (STypeState& ts : typeStates) {
		ts.cost = 0.f;
	}
	const std::vector<CRegionGraph::SChoke>& chokes = graph.GetChokes();
	const SCellMask& mask = graph.GetMask();
	for (const auto& kv : enemies) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* cdef = e->GetCircuitDef();
		if ((cdef == nullptr) || e->IsDead()) {
			continue;  // type unknown: never seen in LOS
		}
		const int c = ClassOf(cdef);
		if (c >= 0) {
			typeStates[c].cost += e->GetCost() * enemyMgr->GetArmyCostWeight(e, frame, COST_HALF_LIFE);
			if (e->IsInLOS() && (moveClasses[c].role != MoveRole::NAVAL)) {
				typeStates[c].lastSeen = frame;
			}
		} else if (!cdef->IsMobile() && e->IsInLOS() && (factories.find(kv.first) == factories.end())
			&& std::any_of(cdef->GetBuildOptions().begin(), cdef->GetBuildOptions().end(), [this](CCircuitDef::Id id) {
				const CCircuitDef* option = circuit->GetCircuitDef(id);
				return (option != nullptr) && option->IsMobile();
			}))
		{
			// A factory (air ones too: a base is a base)
			std::vector<int>& classes = factories[kv.first];
			for (CCircuitDef::Id id : cdef->GetBuildOptions()) {
				const int option = ClassOf(circuit->GetCircuitDef(id));
				if ((option >= 0) && (std::find(classes.begin(), classes.end(), option) == classes.end())) {
					classes.push_back(option);
					typeStates[option].factories.insert(kv.first);
					typeStates[option].lastSeen = frame;
				}
			}
			factoryTeams.insert(e->GetUnit()->GetTeam());
			AddFactory(e->GetPos(), e->GetUnit()->GetAllyTeam());
		}
		// Artillery in range of a choke's defences: no new towers there for a while
		if (e->IsInRadarOrLOS() && cdef->IsEnemyRoleAny(CCircuitDef::GetMask(ROLE_TYPE(ARTY)))) {
			const float range = cdef->GetMaxRange() + config.setback[1] * mainRange;
			for (const CRegionGraph::SChoke& choke : chokes) {
				const AIFloat3 centre(mask.CentreX(choke.centre), 0.f, mask.CentreZ(choke.centre));
				if (centre.SqDistance2D(e->GetPos()) < SQUARE(range)) {
					artySeen[choke.id] = frame;
				}
			}
		}
	}
}

bool CChokeMap::IsArtilleryNear(int choke, int frame) const
{
	auto it = artySeen.find(graph.GetChokes()[choke].id);
	return (it != artySeen.end()) && (frame < it->second + ARTY_FRAMES);
}

/*
 * An enemy factory joins its ally team's source group, else the box group it stands in, else a new group. A group
 * switches from its box to factories once, and after that its sources only add
 */
void CChokeMap::AddFactory(const AIFloat3& pos, int allyTeam)
{
	auto isOwner = [allyTeam](const SSourceGroup& g) { return g.allyTeam == allyTeam; };
	auto isBoxOf = [&pos](const SSourceGroup& g) {
		return (g.allyTeam < 0) && !g.isGuess && std::any_of(g.boxes.begin(), g.boxes.end(), [&pos](const SRect& r) {
			return r.Contains(pos);
		});
	};
	auto it = std::find_if(sourceGroups.begin(), sourceGroups.end(), isOwner);
	if (it == sourceGroups.end()) {
		it = std::find_if(sourceGroups.begin(), sourceGroups.end(), isBoxOf);
	}
	if (it == sourceGroups.end()) {
		// The mirror guess goes with the first real factory, and so do the destinations it placed
		const size_t count = sourceGroups.size();
		sourceGroups.erase(std::remove_if(sourceGroups.begin(), sourceGroups.end(), [](const SSourceGroup& g) {
			return g.isGuess;
		}), sourceGroups.end());
		if ((sourceGroups.size() != count) && isReady) {
			destinations.clear();  // made again below, once the sides are
		}
		sourceGroups.push_back(SSourceGroup());
		it = sourceGroups.end() - 1;
	}
	it->allyTeam = allyTeam;
	it->factoryPos.push_back(pos);

	// Once every enemy ally team has a factory located, the boxes nobody came from are unused
	const int located = std::count_if(sourceGroups.begin(), sourceGroups.end(), [](const SSourceGroup& g) {
		return !g.factoryPos.empty();
	});
	if (located >= enemyAllyCount) {
		sourceGroups.erase(std::remove_if(sourceGroups.begin(), sourceGroups.end(), [](const SSourceGroup& g) {
			return g.factoryPos.empty();
		}), sourceGroups.end());
	}
	isSourceDirty = true;
	isOpennessDirty = true;
	UpdateSides();
	if (destinations.empty() && isReady) {
		MakeDestinations();
	}
	nextAnalysisFrame = circuit->GetLastFrame();
}

/*
 * The type set rules:
 * - Opening: the default holds until a factory was seen for every enemy team or 5 minutes pass, and something was
 *   seen. Then the default types never seen leave.
 * - Joining: a factory that builds the type, or one of its units (no commanders), was seen.
 * - Leaving: every known factory for it was seen dead, and nothing of it was seen for 5 minutes.
 * - Gating (the masks the threat graph is built on): see UpdateGating.
 * Ships never join: they don't walk through chokes
 */
CChokeMap::STypeChange CChokeMap::UpdateTypeSet()
{
	const int frame = circuit->GetLastFrame();
	const size_t n = moveClasses.size();
	std::vector<bool> wasIn(n), wasGating(n);
	for (size_t c = 0; c < n; ++c) {
		wasIn[c] = typeStates[c].isInSet;
		wasGating[c] = IsGating(c);
	}

	for (STypeState& ts : typeStates) {
		ts.isDefault &= (ts.lastSeen < 0);
	}
	if (isOpening) {
		const bool isAnySeen = std::any_of(typeStates.begin(), typeStates.end(), [](const STypeState& ts) {
			return ts.lastSeen >= 0;
		});
		const bool isScouted = (int)factoryTeams.size() >= circuit->GetCallback()->GetEnemyTeamSize();
		if (isAnySeen && (isScouted || (frame >= OPENING_FRAMES))) {
			isOpening = false;
			for (STypeState& ts : typeStates) {
				if (ts.isDefault) {
					ts.isInSet = false;
					ts.isDefault = false;
				}
			}
		}
	}
	for (size_t c = 0; c < n; ++c) {
		STypeState& ts = typeStates[c];
		const bool isRecent = (ts.lastSeen >= 0) && (frame < ts.lastSeen + LEAVE_FRAMES);
		if (!ts.isInSet && isRecent && (moveClasses[c].role != MoveRole::NAVAL)) {
			ts.isInSet = true;
		} else if (ts.isInSet && !ts.isDefault && !isRecent && ts.factories.empty()) {
			ts.isInSet = false;
		}
	}
	const bool wasCrosser = isCliffCrosserArmy;
	UpdateGating(UpdateShares());

	STypeChange change;
	for (size_t c = 0; c < n; ++c) {
		if (typeStates[c].isInSet && !wasIn[c]) {
			change.joined.push_back(c);
		} else if (!typeStates[c].isInSet && wasIn[c]) {
			change.left.push_back(c);
		}
		change.isGating |= (IsGating(c) != wasGating[c]);
	}
	if (change.isGating || !change.joined.empty() || !change.left.empty() || (isCliffCrosserArmy != wasCrosser)) {
		circuit->DLOG("CHOKE type set: %s", DescribeTypeSet().c_str());
	}
	return change;
}

/*
 * The threat graph's masks, one per SMoveClass::graphClass: spiders and jumpers count with the kbots they walk as. A
 * mask's share is the faded army cost of the types that walk as it over the set's total plus the prior, which counts
 * for nobody: a lone Flea or a new factory's first units don't reach it. A mask gates once its share reaches
 * choke.gate_share, or once it is the biggest of an army of at least the prior, and stops when its share falls below
 * half of choke.gate_share: the graph follows the army's mix both ways, and a mix near the line doesn't flip it on
 * every scan. Until a mask first gates (no army seen yet), the vehicles gate: the ground types that climb the least,
 * so the most regions; with no vehicle type in the game, the ground types and hovers. Once one has, an army that
 * died or faded under the prior keeps the masks it had: the graph doesn't flip back and forth over a few units.
 * The spiders' and jumpers' own share (the turret picker drops traffic for it) switches the same way
 */
void CChokeMap::UpdateGating(float total)
{
	const size_t n = typeStates.size();
	const float denom = total + SHARE_PRIOR;
	const float off = 0.5f * config.gateShare;
	std::vector<float> maskCost(n, 0.f);
	float crosserCost = 0.f;
	bool isVehicle = false;
	for (size_t c = 0; c < n; ++c) {
		const SMoveClass& mc = moveClasses[c];
		isVehicle |= mc.isVehicle;
		if (typeStates[c].isInSet) {
			maskCost[mc.graphClass] += typeStates[c].cost;
			if ((mc.kind == MoveKind::CLIMBER) || (mc.kind == MoveKind::JUMPER)) {
				crosserCost += typeStates[c].cost;
			}
		}
	}
	int biggest = -1;
	for (size_t c = 0; c < n; ++c) {
		if ((maskCost[c] > 0.f) && ((biggest < 0) || (maskCost[c] > maskCost[biggest]))) {
			biggest = c;
		}
	}
	bool isAnyMask = false;
	for (size_t c = 0; c < n; ++c) {
		STypeState& ts = typeStates[c];
		ts.graphShare = maskCost[c] / denom;
		ts.isMaskOn = (ts.graphShare >= config.gateShare) || (((int)c == biggest) && (total >= SHARE_PRIOR))
				|| (ts.isMaskOn && (ts.graphShare >= off));
		isAnyMask |= ts.isMaskOn;
	}
	isArmyGraph |= isAnyMask;
	for (size_t c = 0; (c < n) && (isAnyMask || !isArmyGraph); ++c) {
		typeStates[c].isGating = isAnyMask ? typeStates[c].isMaskOn
				: isVehicle ? moveClasses[c].isVehicle
				: (moveClasses[c].role == MoveRole::GATING);
	}
	const float crosserShare = crosserCost / denom;
	isCliffCrosserArmy = (crosserShare >= config.gateShare) || (isCliffCrosserArmy && (crosserShare >= off));
}

/*
 * Each type in the set: what it shapes the graph as, and its graph share (UpdateGating). A type walking as another
 * shows its own cost's share; a mask gating for a type not in the set (the vehicles' default) is "assumed"
 */
std::string CChokeMap::DescribeTypeSet() const
{
	std::string text;
	const float denom = std::accumulate(typeStates.begin(), typeStates.end(), SHARE_PRIOR,
			[](float sum, const STypeState& ts) { return ts.isInSet ? sum + ts.cost : sum; });
	for (size_t c = 0; c < moveClasses.size(); ++c) {
		const STypeState& ts = typeStates[c];
		const int g = moveClasses[c].graphClass;
		if (!ts.isInSet) {
			if (ts.isGating) {
				text += (text.empty() ? "" : " ") + moveClasses[c].name
						+ (ts.isMaskOn ? utils::float_to_string(ts.graphShare, "(gating %.2f)") : "(gating, assumed)");
			}
			continue;
		}
		text += (text.empty() ? "" : " ") + moveClasses[c].name
				+ (((int)c != g) ? "(as " + moveClasses[g].name + utils::float_to_string(ts.cost / denom, " %.2f)")
				: utils::float_to_string(ts.graphShare, IsGating(c) ? "(gating %.2f)" : "(leak %.2f)"));
	}
	if (isCliffCrosserArmy) {
		text += "; spiders and jumpers are a big share";
	}
	return text;
}

/*
 * A type's share is (its faded cost + prior / n) / (total faded cost + prior), for n types in the set. Returns the total
 */
float CChokeMap::UpdateShares()
{
	int count = 0;
	float total = 0.f;
	for (const STypeState& ts : typeStates) {
		if (ts.isInSet) {
			++count;
			total += ts.cost;
		}
	}
	for (STypeState& ts : typeStates) {
		ts.share = ts.isInSet ? (ts.cost + SHARE_PRIOR / count) / (total + SHARE_PRIOR) : 0.f;
	}
	return total;
}

void CChokeMap::Reblend()
{
	std::vector<std::pair<int, float>> shares;
	for (size_t c = 0; c < moveClasses.size(); ++c) {
		STypeState& ts = typeStates[c];
		ts.blendShare = ts.isInSet ? ts.share : -1.f;
		if (ts.isInSet) {
			shares.push_back({moveClasses[c].key, ts.share});
		}
	}
	traffic.Blend(shares);
	UpdateChokeTraffic();
	blendFrame = circuit->GetLastFrame();
	++version;
}

std::vector<AIFloat3> CChokeMap::GetEnemyBases() const
{
	std::vector<AIFloat3> bases;
	for (const SSourceGroup& g : sourceGroups) {
		if (!g.factoryPos.empty()) {
			bases.insert(bases.end(), g.factoryPos.begin(), g.factoryPos.end());
		} else {
			for (const SRect& r : g.boxes) {
				bases.push_back(AIFloat3((r.x0 + r.x1) * 0.5f, 0.f, (r.z0 + r.z1) * 0.5f));
			}
		}
	}
	return bases;
}

/*
 * Per source group, its traffic cells: its factories once one is seen, else every cell under its boxes
 */
std::vector<CTrafficField::Cells> CChokeMap::GetSourceCells() const
{
	std::vector<CTrafficField::Cells> sources;
	const int width = traffic.GetWidth();
	for (const SSourceGroup& g : sourceGroups) {
		CTrafficField::Cells cells;
		if (!g.factoryPos.empty()) {
			for (const AIFloat3& pos : g.factoryPos) {
				cells.push_back(traffic.IndexAt(pos.x, pos.z));
			}
		} else {
			for (const SRect& r : g.boxes) {
				ForEachCellIn(width, traffic.GetHeight(), traffic.GetCellSize(), r.x0, r.z0, r.x1, r.z1, [&](int x, int z) {
					cells.push_back(z * width + x);
				});
			}
		}
		std::sort(cells.begin(), cells.end());
		cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
		if (!cells.empty()) {
			sources.push_back(std::move(cells));
		}
	}
	return sources;
}

} // namespace circuit
