/*
 * ChokeOverlay.cpp
 *
 *  Created on: Nov 11, 2026
 *      Author: Claude
 */

#include "terrain/ChokeOverlay.h"
#include "terrain/ChokeMap.h"
#include "module/ChokeDefence.h"
#include "module/StrategyGrid.h"
#include "module/Frontline.h"
#include "module/MilitaryManager.h"
#include "module/SensorPlanner.h"
#include "module/SpotScorer.h"
#include "module/BuilderManager.h"
#include "module/TurretPicker.h"
#include "setup/DefenceMatrix.h"
#include "setup/SetupData.h"
#include "terrain/TerrainManager.h"
#include "unit/ally/AllyTeam.h"
#include "CircuitAI.h"
#include "util/GameAttribute.h"
#include "util/FileSystem.h"
#include "util/Utils.h"

#include "spring/SpringCallback.h"
#include "spring/SpringMap.h"

#include "AIColor.h"
#include "DataDirs.h"
#include "Drawer.h"
#include "Figure.h"
#include "Game.h"
#include "Log.h"
#include "UnitDef.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace circuit {

using namespace springai;

#define LIVE_FRAMES		(FRAMES_PER_SEC * 10)  // layers fed by other modules redraw this often
#define SIDES_FRAMES	(FRAMES_PER_SEC * 4)  // the sides layer follows units moving: it costs a few short messages
#define TRAFFIC_SHOWN	1500  // busiest traffic cells drawn
#define COMMAND			"choke_overlay"

namespace {

const char* LAYER_NAMES[] = {"chokes", "pockets", "lines", "ranks", "traffic", "spots", "radar", "regions", "sides",
		"turrets", "grid"};

AIColor ColourOf(int colour)
{
	static const AIColor colours[] = {
		AIColor(0.2f, 0.9f, 0.2f),  // GREEN
		AIColor(0.6f, 0.6f, 0.6f),  // GREY
		AIColor(1.0f, 0.2f, 0.2f),  // RED
		AIColor(1.0f, 0.6f, 0.1f),  // ORANGE
		AIColor(1.0f, 1.0f, 0.2f),  // YELLOW
		AIColor(0.2f, 0.4f, 1.0f),  // BLUE
		AIColor(0.2f, 0.9f, 0.9f),  // CYAN
		AIColor(1.0f, 1.0f, 1.0f),  // WHITE
		AIColor(1.0f, 0.3f, 1.0f),  // MAGENTA
		AIColor(0.5f, 0.05f, 0.05f),  // DARK_RED
	};
	return colours[colour];
}

}  // namespace

CChokeOverlay::CChokeOverlay(CChokeMap* chokeMap)
		: chokeMap(chokeMap)
		, circuit(chokeMap->GetAuthority())
		, isOn(false)
		, isLabels(false)
		, layer(Layer::CHOKES)
		, typeClass(-1)
		, drawnVersion(-1)
		, drawnFrame(-1)
		, commandFrame(-1)
		, drawnGrid(nullptr)
		, isWidgetDrawn(false)
		, isGridSent(false)
		, isWidgetHinted(false)
{
	isLabels = !IsHumanIn(true);
}

CChokeOverlay::~CChokeOverlay()
{
}

void CChokeOverlay::SetAuthority(CCircuitAI* authority)
{
	circuit = authority;
	isWidgetDrawn = false;  // the new authority may run on another machine
	isGridSent = false;
}

bool CChokeOverlay::OnChat(CCircuitAI* ai, int playerId, const char* message)
{
	std::istringstream in(message);
	std::string word;
	if (!(in >> word) || (word != COMMAND)) {
		return false;
	}
	const int frame = ai->GetLastFrame();
	if ((frame == commandFrame) && (command == message)) {
		return true;  // one of our allied AIs got it first
	}
	commandFrame = frame;
	command = message;
	// From our ally team, or from a spectator of a game with no human opponents
	COOAICallback* clb = ai->GetCallback();
	const int team = clb->Game_GetPlayerTeam(playerId);
	const bool isOurs = (team >= 0) && (clb->Game_GetTeamAllyTeam(team) == ai->GetAllyTeamId());
	if (!isOurs && ((team >= 0) || IsHumanIn(false))) {
		return true;
	}

	std::string verb;
	in >> verb;
	const auto layerIt = std::find(std::begin(LAYER_NAMES), std::end(LAYER_NAMES), verb);
	if (verb.empty() || (verb == "toggle")) {
		Toggle();
	} else if (verb == "next") {
		NextLayer();
	} else if (layerIt != std::end(LAYER_NAMES)) {
		layer = static_cast<Layer>(layerIt - std::begin(LAYER_NAMES));
		isOn = true;
		chokeMap->Request();
		Draw();
		Say(std::string("layer ") + verb);
	} else if (verb == "labels") {
		isLabels = !isLabels;
		Say(isLabels ? "labels on" : "labels off");
		Draw();
	} else if (verb == "set") {
		std::string key, value;
		in >> key;
		std::getline(in >> std::ws, value);
		SetValue(key, value);
	} else if (verb == "save") {
		Save();
	} else if (verb == "turret") {
		OrderTurret(in);
	} else {
		ShowType(verb);
	}
	return true;
}

void CChokeOverlay::Update()
{
	if (!isOn) {
		return;
	}
	const bool isLive = (layer == Layer::LINES) || (layer == Layer::RANKS) || (layer == Layer::SPOTS)
			|| (layer == Layer::RADAR) || (layer == Layer::TURRETS) || (layer == Layer::SIDES);
	const int liveFrames = (layer == Layer::SIDES) ? SIDES_FRAMES : LIVE_FRAMES;
	const int frame = circuit->GetLastFrame();
	if ((drawnVersion != chokeMap->GetVersion()) || (isLive && (frame >= drawnFrame + liveFrames))
		|| ((layer == Layer::GRID) && (GetShownGrid() != drawnGrid)))
	{
		Draw();
	}
}

void CChokeOverlay::OnGraphBuilt()
{
	isGridSent = false;
	if (isOn) {
		Say("threat graph rebuilt: " + DescribeGraph());
	}
}

/*
 * Its size and the enemy types it was built from: a mask that starts or stops gating (choke.gate_share) opens or
 * closes walls the old graph had, so its chokes can move a long way
 */
std::string CChokeOverlay::DescribeGraph() const
{
	const CRegionGraph& graph = chokeMap->GetGraph();
	return utils::int_to_string(graph.GetRegions().size(), "%i regions, ")
			+ utils::int_to_string(graph.GetChokes().size(), "%i chokes") + chokeMap->DescribeRelaxed()
			+ "; enemy types: " + chokeMap->DescribeTypeSet()
			+ "; '" COMMAND " <class>' shows one class's own graph";
}

void CChokeOverlay::Toggle()
{
	isOn = !isOn;
	if (!isOn) {
		Clear();
		ClearWidget();
		Say("off");
		return;
	}
	chokeMap->Request();  // builds it if no feature asked for it
	Draw();
	Say(std::string("on, layer ") + LAYER_NAMES[static_cast<int>(layer)] + ", openness "
			+ utils::float_to_string(chokeMap->GetOpenness(), "%.2f ") + CChokeMap::GetBandName(chokeMap->GetOpennessBand())
			+ (chokeMap->IsReady() ? "; " + DescribeGraph() : " (building)"));
}

void CChokeOverlay::NextLayer()
{
	layer = static_cast<Layer>((static_cast<int>(layer) + 1) % static_cast<int>(Layer::COUNT));
	isOn = true;
	chokeMap->Request();
	Draw();
	Say(std::string("layer ") + LAYER_NAMES[static_cast<int>(layer)]);
}

/*
 * One movement class's own graph (by its name or a unit def's), "all" for the threat graph
 */
void CChokeOverlay::ShowType(const std::string& name)
{
	if (name == "all") {
		typeClass = -1;
		Say("threat graph");
		Draw();
		return;
	}
	const int classIdx = chokeMap->FindMoveClass(name);
	if (classIdx < 0) {
		std::string names;
		for (const CChokeMap::SMoveClass& mc : chokeMap->GetMoveClasses()) {
			names += " " + mc.name;
		}
		Say("unknown command or movement class '" + name + "'; classes:" + names);
		return;
	}
	typeClass = classIdx;
	typeGraph.Build(chokeMap->GetClassMask(classIdx), chokeMap->GetGraphParams());
	Say(chokeMap->GetMoveClasses()[classIdx].name + ": " + utils::int_to_string(typeGraph.GetRegions().size(), "%i regions, ")
			+ utils::int_to_string(typeGraph.GetChokes().size(), "%i chokes"));
	isOn = true;
	Draw();
}

/*
 * Tuning keys as in the "choke" config block (quota.hold_choke as hold_choke), then a rebuild. Only in games with no
 * human opponents
 */
void CChokeOverlay::SetValue(const std::string& key, const std::string& value)
{
	if (IsHumanIn(false)) {
		Say("set is off in games with human opponents");
		return;
	}
	if (key.compare(0, 7, "turret.") == 0) {
		if (SetTurretValue(key.substr(7), value)) {
			Say(key + " = " + value);
		} else {
			Say("can't set '" + key + "' to '" + value + "'");
		}
		return;
	}
	CChokeMap::SConfig& c = chokeMap->GetConfig();
	const std::map<std::string, float*> floats = {
		{"region.min_area", &c.minArea}, {"region.merge", &c.merge}, {"region.min_share", &c.minShare},
		{"defensible", &c.defensible}, {"near", &c.nearRanges}, {"lane", &c.lane}, {"gate_share", &c.gateShare},
		{"traffic.spread", &c.spread},
		{"spot.radius", &c.spotRadius}, {"spot.height", &c.spotHeight}, {"spot.height_cap", &c.spotHeightCap},
		{"spot.enemy", &c.spotEnemy}, {"spot.forward", &c.spotForward}, {"spot.view", &c.spotView},
		{"radar.min_gain", &c.radarGain}, {"radar.share", &c.radarShare}, {"radar.enemy", &c.radarEnemy},
		{"radar.inside", &c.radarInside}, {"radar.guard_radius", &c.radarGuardRadius},
	};
	const std::map<std::string, bool*> flags = {
		{"enable", &c.isChoke}, {"spot.enable", &c.isSpot}, {"radar.enable", &c.isRadar},
		{"expand", &c.isExpand}, {"hold_choke", &c.isHold},
	};
	// Read into copies, so a bad value changes nothing
	std::istringstream in(value);
	auto floatIt = floats.find(key);
	auto flagIt = flags.find(key);
	bool isRead = false;
	if (floatIt != floats.end()) {
		float v;
		isRead = bool(in >> v);
		if (isRead) {
			*floatIt->second = v;
		}
	} else if (flagIt != flags.end()) {
		bool v;
		isRead = bool(in >> std::boolalpha >> v);
		if (isRead) {
			*flagIt->second = v;
		}
	} else if ((key == "entrances") || (key == "region.min_count")) {
		int v;
		isRead = bool(in >> v);
		if (isRead) {
			((key == "entrances") ? c.entrances : c.minCount) = v;
		}
	} else if (key == "setback") {
		float a, b;
		isRead = bool(in >> a >> b);
		if (isRead) {
			c.setback[0] = a;
			c.setback[1] = b;
		}
	}
	if (!isRead) {
		Say("can't set '" + key + "' to '" + value + "'");
		return;
	}
	Say(key + " = " + value + ", rebuilding");
	chokeMap->Rebuild();
}

/*
 * The turret picker's keys as in the "turret" config block, on the AI that answers; the def lists aren't settable.
 * share sets the turret account's share (porcupine.budget.share), which porc spends from too
 */
bool CChokeOverlay::SetTurretValue(const std::string& key, const std::string& value)
{
	CTurretPicker::SConfig& c = circuit->GetMilitaryManager()->GetTurretPicker()->GetConfig();
	const std::map<std::string, float*> floats = {
		{"radius", &c.radius}, {"min_value", &c.minValue}, {"traffic", &c.traffic}, {"horizon", &c.horizon},
		{"ally", &c.ally}, {"protect_range", &c.protectRange}, {"enemy", &c.enemy}, {"front", &c.front},
		{"view", &c.view},
		{"height", &c.height}, {"choke", &c.choke}, {"choke_depth", &c.chokeDepth}, {"choke_econ", &c.chokeEcon},
		{"choke_enemy", &c.chokeEnemy}, {"choke_cap", &c.chokeCap}, {"choke_shield", &c.chokeShield},
		{"enemy_reach", &c.enemyReach}, {"ally_radius", &c.allyRadius}, {"cooldown", &c.cooldown},
		{"share", circuit->GetMilitaryManager()->GetTurretShare()}, {"after_flee_since", &c.afterFleeSince}, {"defended_radius", &c.defendedRadius},
		{"short_choke_reach", &c.shortChokeReach}, {"enemy_line_reach", &c.enemyLineReach},
		{"enemy_line_budget", &c.enemyLineBudget},
		{"artillery_reach", &c.artilleryReach},
		{"creep_income", &c.creepIncome}, {"creep_interval", &c.creepInterval}, {"creep_step", &c.creepStep},
		{"creep_margin", &c.creepMargin}, {"creep_radius", &c.creepRadius}, {"creep_budget", &c.creepBudget},
	};
	const std::map<std::string, int*> ints = {
		{"creep_builders", &c.creepBuilders}, {"creep_losses", &c.creepLosses},
	};
	const std::map<std::string, bool*> flags = {
		{"after_flee", &c.isAfterFlee}, {"near_enemy", &c.isNearEnemy}, {"short_choke", &c.isShortChoke},
		{"enemy_line", &c.isEnemyLine}, {"enemy_line_first", &c.isEnemyLineFirst},
		{"artillery", &c.isArtillery}, {"creep", &c.isCreep},
	};
	std::istringstream in(value);
	auto floatIt = floats.find(key);
	auto flagIt = flags.find(key);
	auto intIt = ints.find(key);
	if (floatIt != floats.end()) {
		float v;
		if (in >> v) {
			*floatIt->second = v;
			return true;
		}
	} else if (flagIt != flags.end()) {
		bool v;
		if (in >> std::boolalpha >> v) {
			*flagIt->second = v;
			return true;
		}
	} else if (intIt != ints.end()) {
		int v;
		if (in >> v) {
			*intIt->second = v;
			return true;
		}
	}
	return false;
}

/*
 * choke_overlay turret <x> <z> [def]: our nearest free constructor orders a turret there (the picker's choice of the
 * porcupine list, or def), and the turrets layer shows the pick. Only in games with no human opponents
 */
void CChokeOverlay::OrderTurret(std::istringstream& in)
{
	if (IsHumanIn(false)) {
		Say("turret is off in games with human opponents");
		return;
	}
	float x, z;
	if (!(in >> x >> z)) {
		Say("usage: turret <x> <z> [def]");
		return;
	}
	std::string name;
	CCircuitDef* def = nullptr;
	if (in >> name) {
		def = circuit->GetCircuitDef(name.c_str());
		if (def == nullptr) {
			Say("unknown def '" + name + "'");
			return;
		}
	}
	AIFloat3 pos(x, 0.f, z);
	CTerrainManager::CorrectPosition(pos);
	Say("turret: " + circuit->GetBuilderManager()->OrderTurretAt(pos, def));
	layer = Layer::TURRETS;
	isOn = true;
	chokeMap->Request();
	Draw();
}

/*
 * The chokes and point classes as a JSON fixture, which debug builds compare against at start
 */
void CChokeOverlay::Save()
{
	if (IsHumanIn(false)) {
		Say("save is off in games with human opponents");
		return;
	}
	const std::string relPath = "choke/" + utils::MakeFileSystemCompatible(circuit->GetMap()->GetName()) + ".json";
	DataDirs* dataDirs = circuit->GetCallback()->GetDataDirs();
	char absPath[2048];
	const bool isLocated = dataDirs->LocatePath(absPath, sizeof(absPath), relPath.c_str(), true /*writeable*/,
			true /*create*/, false /*dir*/, false /*common*/);
	delete dataDirs;
	std::ofstream file;
	if (isLocated) {
		file.open(absPath);
		file << chokeMap->MakeFixture();
	}
	Say((isLocated && file.good()) ? std::string("saved ") + absPath : "can't write " + relPath);
}

bool CChokeOverlay::IsHumanIn(bool isAlly) const
{
	CSetupData& setupData = circuit->GetGameAttribute()->GetSetupData();
	COOAICallback* clb = circuit->GetCallback();
	for (int i = 0; i < setupData.GetAllyTeamCount(); ++i) {
		if ((i == circuit->GetAllyTeamId()) != isAlly) {
			continue;
		}
		for (int team : setupData.GetAllyTeam(i)->GetTeamIds()) {
			if (!clb->Team_HasAIController(team)) {
				return true;
			}
		}
	}
	return false;
}

void CChokeOverlay::Say(const std::string& text) const
{
	circuit->LOG("CHOKE overlay: %s", text.c_str());
	circuit->GetGame()->SendTextMessage(("/say a:<CircuitAI> " COMMAND ": " + text).c_str(), 0);
}

void CChokeOverlay::Draw()
{
	Clear();
	drawnVersion = chokeMap->GetVersion();
	drawnFrame = circuit->GetLastFrame();
	if (!isOn || (layer != Layer::SIDES)) {
		ClearWidget();
	}
	if (!isOn || !chokeMap->IsReady()) {
		return;
	}
	const CRegionGraph& graph = (typeClass >= 0) ? typeGraph : chokeMap->GetGraph();
	switch (layer) {
		case Layer::CHOKES: {
			DrawChokes(graph);
			DrawLanes();
		} break;
		case Layer::POCKETS: DrawPockets(); break;
		case Layer::LINES: DrawLines(); break;
		case Layer::RANKS: DrawRanks(); break;
		case Layer::TRAFFIC: DrawTraffic(); break;
		case Layer::SPOTS: DrawSpots(); break;
		case Layer::RADAR: DrawRadar(); break;
		case Layer::REGIONS: DrawRegions(graph); break;
		case Layer::SIDES: DrawSides(); break;
		case Layer::TURRETS: DrawTurrets(); break;
		case Layer::GRID: DrawGrid(); break;
		default: break;
	}
}

void CChokeOverlay::Clear()
{
	Figure* figure = circuit->GetDrawer()->GetFigure();
	for (const auto& kv : groups) {
		figure->Remove(kv.second);
	}
	delete figure;
	groups.clear();
	for (const AIFloat3& pos : labels) {
		circuit->GetDrawer()->DeletePointsAndLines(pos);
	}
	labels.clear();
}

/*
 * Defensible chokes green, wider ones grey, each from end to end of its line; a cut across open ground is labelled so
 */
void CChokeOverlay::DrawChokes(const CRegionGraph& graph)
{
	const SCellMask& mask = graph.GetMask();
	for (const CRegionGraph::SChoke& choke : graph.GetChokes()) {
		AIFloat3 a, b;
		GetChokeEnds(graph, choke, a, b);
		const Colour colour = choke.isDefensible ? Colour::GREEN : Colour::GREY;
		AddLine(OnGround(a.x, a.z), OnGround(b.x, b.z), colour, 24.f);
		AddLabel(OnGround(mask.CentreX(choke.centre), mask.CentreZ(choke.centre)),
				utils::int_to_string(choke.id, choke.isCut ? "cut %i" : "choke %i")
				+ utils::int_to_string(choke.width, ", %i wide"));
	}
}

void CChokeOverlay::DrawLanes()
{
	for (const CChokeMap::SLane& lane : chokeMap->GetLanes()) {
		const AIFloat3 along = lane.dir * lane.halfLength;
		const AIFloat3 across = AIFloat3(-lane.dir.z, 0.f, lane.dir.x) * lane.halfWidth;
		const AIFloat3 corners[] = {lane.centre + along + across, lane.centre + along - across,
				lane.centre - along - across, lane.centre - along + across};
		for (int i = 0; i < 4; ++i) {
			const AIFloat3& p = corners[i];
			const AIFloat3& q = corners[(i + 1) % 4];
			AddLine(OnGround(p.x, p.z), OnGround(q.x, q.z), Colour::YELLOW, 8.f);
		}
	}
}

/*
 * Each pocket's entrances by its mode (green at chokes, white on cluster, grey undecided), its points linked to them;
 * points red when open, green gated, grey unreached; choke points' anchors magenta
 */
void CChokeOverlay::DrawPockets()
{
	const CRegionGraph& graph = chokeMap->GetGraph();
	CDefenceMatrix* defence = circuit->GetAllyTeam()->GetDefenceMatrix().get();
	const std::vector<CChokeMap::SPointInfo>& infos = chokeMap->GetPointInfos();
	for (const CChokeMap::SPocket& pocket : chokeMap->GetPockets()) {
		const CDefenceMatrix::SPocketState* state = defence->GetPocketState(pocket.chokeIds);
		const Colour colour = (state == nullptr) ? Colour::GREY
				: (state->mode == CDefenceMatrix::DefenceMode::CHOKES) ? Colour::GREEN : Colour::WHITE;
		for (int c : pocket.chokes) {
			const AIFloat3 centre = chokeMap->GetCellPos(graph.GetChokes()[c].centre);
			AddCross(centre, colour, 96.f);
			for (int p : pocket.points) {
				AddLine(OnGround(infos[p].pos.x, infos[p].pos.z), OnGround(centre.x, centre.z), Colour::BLUE, 8.f);
			}
		}
		const AIFloat3 first = chokeMap->GetCellPos(graph.GetChokes()[pocket.chokes.front()].centre);
		AddLabel(first, std::string("pocket ") + ((state != nullptr) ? CChokeDefence::GetModeName(state->mode) : "undecided")
				+ (pocket.isQualified ? "" : ", not qualified"));
	}
	for (const CChokeMap::SPointInfo& pi : infos) {
		AddCross(pi.pos, pi.isOpen ? Colour::RED : (pi.pocket < 0) ? Colour::GREY : Colour::GREEN);
		AddLabel(pi.pos, pi.isOpen ? std::string("open") : (pi.pocket < 0) ? std::string("unreached")
				: utils::int_to_string(pi.entrances, "gated %i"));
	}
	for (const auto& kv : defence->GetChokePoints()) {
		AddCross(kv.second.position, Colour::MAGENTA);
		AddLabel(kv.second.position, utils::int_to_string(kv.first, "anchor of choke %i")
				+ utils::float_to_string(kv.second.cost, ", %.0f metal"));
	}
}

/*
 * Current line orange, enemy line red, front line white; hold slots cyan, with their spots
 */
void CChokeOverlay::DrawLines()
{
	const CRegionGraph& graph = chokeMap->GetGraph();
	const std::vector<CRegionGraph::SChoke>& chokes = graph.GetChokes();
	auto drawChoke = [&](int c, Colour colour, float size) {
		AddCross(chokeMap->GetCellPos(chokes[c].centre), colour, size);
	};
	for (int c : chokeMap->GetCurrentLine()) {
		drawChoke(c, Colour::ORANGE, 96.f);
	}
	for (int c : chokeMap->GetEnemyLine()) {
		drawChoke(c, Colour::RED, 64.f);
	}
	for (int c : chokeMap->GetFrontLine()) {
		drawChoke(c, Colour::WHITE, 192.f);
	}
	const CFrontline* frontline = circuit->GetMilitaryManager()->GetFrontline();
	for (const CFrontline::SFront& f : frontline->GetFront()) {
		const int c = graph.FindChoke(f.chokeId);
		if (c >= 0) {
			AddLabel(chokeMap->GetCellPos(chokes[c].centre), utils::float_to_string(f.rank, "front: rank %.1f")
					+ utils::float_to_string(f.wanted, ", wants %.0f") + utils::float_to_string(f.towers, ", towers %.0f")
					+ utils::float_to_string(f.cover * 100.f, ", cover %.0f%%"));
		}
	}
	for (const CFrontline::SHold& hold : frontline->GetHolds()) {
		const int c = graph.FindChoke(hold.chokeId);
		if (c < 0) {
			continue;
		}
		const AIFloat3 centre = chokeMap->GetCellPos(chokes[c].centre);
		drawChoke(c, Colour::CYAN, 64.f);
		if (utils::is_valid(hold.spot)) {
			AddCross(hold.spot, Colour::CYAN);
			AddLine(OnGround(hold.spot.x, hold.spot.z), OnGround(centre.x, centre.z), Colour::CYAN, 8.f);
		}
		AddLabel(centre, (hold.task != nullptr) ? "hold: held" : "hold: free");
	}
}

/*
 * E's chokes: red when defended, white when undefended, grey when not seen enough to say, with E's numbers
 */
void CChokeOverlay::DrawRanks()
{
	const CRegionGraph& graph = chokeMap->GetGraph();
	for (const CFrontline::SRank& rank : circuit->GetMilitaryManager()->GetFrontline()->GetRanks()) {
		const int c = graph.FindChoke(rank.chokeId);
		if (c < 0) {
			continue;
		}
		const AIFloat3 centre = chokeMap->GetCellPos(graph.GetChokes()[c].centre);
		AddCross(centre, rank.isUndefended ? Colour::WHITE : (rank.defence > 0.f) ? Colour::RED : Colour::GREY, 96.f);
		AddLabel(centre, std::string(rank.isHeld ? "enemy-held" : "enemy line")
				+ (rank.isUndefended ? ", undefended" : "") + utils::float_to_string(rank.defence, ": defence %.0f")
				+ utils::float_to_string(rank.value, ", value %.0f")
				+ utils::float_to_string(rank.confidence * 100.f, ", seen %.0f%%"));
	}
}

/*
 * The blended traffic field's busiest cells, bigger and redder the busier
 */
void CChokeOverlay::DrawTraffic()
{
	const CTrafficField& traffic = chokeMap->GetTraffic();
	const int cellCount = traffic.GetWidth() * traffic.GetHeight();
	float maxValue = 0.f;
	for (int cell = 0; cell < cellCount; ++cell) {
		maxValue = std::max(maxValue, traffic.GetAt(cell));
	}
	if (maxValue <= 0.f) {
		return;
	}
	std::vector<std::pair<float, int>> cells;
	for (int cell = 0; cell < cellCount; ++cell) {
		const float value = traffic.GetAt(cell) / maxValue;
		if (value >= 0.2f) {
			cells.push_back({value, cell});
		}
	}
	std::sort(cells.begin(), cells.end(), std::greater<std::pair<float, int>>());
	cells.resize(std::min<size_t>(cells.size(), TRAFFIC_SHOWN));
	const int size = traffic.GetCellSize();
	for (const auto& vc : cells) {
		const AIFloat3 pos((vc.second % traffic.GetWidth() + 0.5f) * size, 0.f, (vc.second / traffic.GetWidth() + 0.5f) * size);
		const Colour colour = (vc.first >= 0.6f) ? Colour::RED : (vc.first >= 0.35f) ? Colour::ORANGE : Colour::YELLOW;
		AddCross(pos, colour, 8.f + 24.f * vc.first);
	}
}

/*
 * The last spot search's candidates: the best green, the next 4 cyan, the rest grey
 */
void CChokeOverlay::DrawSpots()
{
	std::vector<CSpotScorer::SCandidate> candidates = circuit->GetMilitaryManager()->GetSpotScorer()->GetLastCandidates();
	std::sort(candidates.begin(), candidates.end(), [](const CSpotScorer::SCandidate& a, const CSpotScorer::SCandidate& b) {
		return a.score > b.score;
	});
	for (size_t i = 0; i < candidates.size(); ++i) {
		const Colour colour = (i == 0) ? Colour::GREEN : (i < 5) ? Colour::CYAN : Colour::GREY;
		AddCross(candidates[i].pos, colour, (i == 0) ? 64.f : 24.f);
	}
	if (!candidates.empty()) {
		AddLabel(candidates.front().pos, utils::float_to_string(candidates.front().score, "best spot, score %.2f"));
	}
}

/*
 * The last turret order: its radius ring and centre white; candidates that passed the hard rules grey, the best
 * green, the next 4 cyan, and the ones outside our buildings' influence dark red. Tested spots are labelled with
 * value per cost and F, the chosen one with its def and the four terms
 */
void CChokeOverlay::DrawTurrets()
{
	const CTurretPicker::SLast& last = circuit->GetMilitaryManager()->GetTurretPicker()->GetLast();
	if (last.frame < 0) {
		AddLabel(OnGround(CTerrainManager::GetTerrainWidth() * 0.5f, CTerrainManager::GetTerrainHeight() * 0.5f),
				"no turret order yet ('" COMMAND " turret <x> <z> [def]')");
		return;
	}
	const AIFloat3& c = last.centre;
	const int segments = 48;
	for (int i = 0; i < segments; ++i) {
		const float a0 = 2.f * M_PI * i / segments;
		const float a1 = 2.f * M_PI * (i + 1) / segments;
		AddLine(OnGround(c.x + last.radius * std::cos(a0), c.z + last.radius * std::sin(a0)),
				OnGround(c.x + last.radius * std::cos(a1), c.z + last.radius * std::sin(a1)), Colour::WHITE, 8.f);
	}
	AddCross(c, Colour::WHITE, 64.f);
	for (const AIFloat3& pos : last.grid.outside) {
		AddCross(pos, Colour::DARK_RED, 16.f);
	}
	for (const CTurretValue::SCandidate& p : last.grid.passed) {
		AddCross(AIFloat3(p.pos.x, p.pos.y, p.pos.z), Colour::GREY, 16.f);
	}
	const CCircuitDef* def = last.res.def;
	const float cost = (def != nullptr) ? std::max(def->GetCostM(), 1.f) : 1.f;
	const std::vector<CTurretValue::SScored>& scored = last.res.search.scored;
	for (size_t i = 0; i < scored.size(); ++i) {
		const CTurretValue::SScored& s = scored[i];
		const AIFloat3 pos(s.cand.pos.x, s.cand.pos.y, s.cand.pos.z);
		const bool isBest = (i == 0) && last.isFound;
		const Colour colour = isBest ? Colour::GREEN : ((i < 5) && s.isWorth) ? Colour::CYAN : Colour::GREY;
		AddCross(pos, colour, isBest ? 64.f : 24.f);
		if (isBest) {
			char buf[256];
			snprintf(buf, sizeof(buf), "%s %.2f x cost: T %.0f, A %.0f, E %.0f, C %.0f, F %.2f",
					def->GetDef()->GetName(), s.terms.value / cost, s.terms.traffic, s.terms.ally, s.terms.enemy,
					s.terms.choke, s.terms.front);
			AddLabel(OnGround(pos.x, pos.z), buf);
		} else if (i < 40) {
			AddLabel(OnGround(pos.x, pos.z), utils::float_to_string(s.terms.value / cost, "%.2f")
					+ utils::float_to_string(s.terms.front, ", F %.2f") + (s.isWorth ? "" : ", not worth it"));
		}
	}
	if (!last.isFound) {
		AddLabel(OnGround(c.x, c.z), last.line);
	}
}

/*
 * The radar planner's candidates blue, the edge of today's coverage cyan
 */
void CChokeOverlay::DrawRadar()
{
	const CSensorPlanner* planner = circuit->GetMilitaryManager()->GetSensorPlanner();
	for (const AIFloat3& pos : planner->GetCandidates()) {
		AddCross(pos, Colour::BLUE, 32.f);
	}
	const CTrafficField& traffic = chokeMap->GetTraffic();
	const std::vector<uint8_t>& isCovered = planner->GetCovered();
	const int width = traffic.GetWidth();
	const int height = traffic.GetHeight();
	const float size = traffic.GetCellSize();
	const AIFloat3 centre = OnGround(width * size * 0.5f, height * size * 0.5f);
	if ((int)isCovered.size() != width * height) {
		AddLabel(centre, "radar planner off (choke.radar.enable)");
		return;
	}
	for (int z = 0; z < height; ++z) {
		for (int x = 0; x < width; ++x) {
			const bool is = isCovered[z * width + x];
			if ((x + 1 < width) && (is != (bool)isCovered[z * width + x + 1])) {
				AddLine(OnGround((x + 1) * size, z * size), OnGround((x + 1) * size, (z + 1) * size), Colour::CYAN, 8.f);
			}
			if ((z + 1 < height) && (is != (bool)isCovered[(z + 1) * width + x])) {
				AddLine(OnGround(x * size, (z + 1) * size), OnGround((x + 1) * size, (z + 1) * size), Colour::CYAN, 8.f);
			}
		}
	}
	AddLabel(centre, utils::float_to_string(planner->GetCoveredShare() * 100.f, "radar covers %.0f%% of the weight"));
}

/*
 * The graph itself: region centres (green on our side, red on the enemy's, white otherwise) linked to their chokes
 */
void CChokeOverlay::DrawRegions(const CRegionGraph& graph)
{
	const SCellMask& mask = graph.GetMask();
	const bool isThreatGraph = (typeClass < 0);
	for (int r = 0; r < (int)graph.GetRegions().size(); ++r) {
		const CRegionGraph::SRegion& region = graph.GetRegions()[r];
		const AIFloat3 centre = OnGround(mask.CentreX(region.centre), mask.CentreZ(region.centre));
		const Colour colour = !isThreatGraph ? Colour::WHITE : chokeMap->IsOurSide(r) ? Colour::GREEN
				: chokeMap->IsEnemySide(r) ? Colour::RED : Colour::WHITE;
		AddCross(centre, colour, 96.f);
		for (int c : region.chokes) {
			const int cell = graph.GetChokes()[c].centre;
			AddLine(centre, OnGround(mask.CentreX(cell), mask.CentreZ(cell)), Colour::BLUE, 8.f);
		}
		std::string text = utils::int_to_string(region.id, "region %i") + utils::int_to_string(region.area, ", %i cells");
		if (isThreatGraph) {
			text += chokeMap->IsOurGround(r) ? ", our ground" : chokeMap->IsEnemyGround(r) ? ", enemy ground" : "";
		}
		AddLabel(centre, text);
	}
}

void CChokeOverlay::GetChokeEnds(const CRegionGraph& graph, const CRegionGraph::SChoke& choke,
		AIFloat3& outA, AIFloat3& outB) const
{
	const SCellMask& mask = graph.GetMask();
	int a = choke.line.front(), b = choke.line.front();
	float bestSq = -1.f;
	for (int i : choke.line) {
		for (int j : choke.line) {
			const float sq = SQUARE(mask.CentreX(i) - mask.CentreX(j)) + SQUARE(mask.CentreZ(i) - mask.CentreZ(j));
			if (sq > bestSq) {
				bestSq = sq;
				a = i;
				b = j;
			}
		}
	}
	outA = AIFloat3(mask.CentreX(a), 0.f, mask.CentreZ(a));
	outB = AIFloat3(mask.CentreX(b), 0.f, mask.CentreZ(b));
}

/*
 * quota.strategy's grid (CStrategyGrid): a red line on the border of two neighbouring cells that both have nodes but no
 * link (a cliff or wall between them), an orange cross on each node of a cell split in parts (either side of an edge)
 */
void CChokeOverlay::DrawGrid()
{
	drawnGrid = GetShownGrid();
	if (drawnGrid == nullptr) {
		return;  // the controller builds a grid for its groups' movement types
	}
	const CStrategyGrid& grid = *drawnGrid;
	const float size = grid.GetCellSize();
	for (int cz = 0; cz < grid.GetCellZSize(); ++cz) {
		for (int cx = 0; cx < grid.GetCellXSize(); ++cx) {
			const int cell = cz * grid.GetCellXSize() + cx;
			const int begin = grid.GetCellBegin(cell), end = grid.GetCellBegin(cell + 1);
			for (int n = begin; (end - begin > 1) && (n < end); ++n) {
				AddCross(grid.GetNode(n).pos, Colour::ORANGE, 24.f);
			}
			// The cell to the right and the one below
			for (int side = 0; (side < 2) && (begin < end); ++side) {
				const int nx = cx + 1 - side, nz = cz + side;
				if ((nx >= grid.GetCellXSize()) || (nz >= grid.GetCellZSize())) {
					continue;
				}
				const int ncell = nz * grid.GetCellXSize() + nx;
				if (grid.GetCellBegin(ncell) == grid.GetCellBegin(ncell + 1)) {
					continue;  // impassable: the terrain shows it
				}
				bool isLinked = false;
				for (int n = begin; (n < end) && !isLinked; ++n) {
					for (int e = grid.GetNode(n).edgeBegin; (e < grid.GetNode(n).edgeEnd) && !isLinked; ++e) {
						isLinked = (grid.GetNode(grid.GetEdge(e).to).cell == ncell);
					}
				}
				if (!isLinked) {
					const float x = (cx + 1) * size, z = (cz + 1) * size;  // the shared border's far end
					AddLine(OnGround(side ? cx * size : x, side ? z : cz * size), OnGround(x, z), Colour::RED, 12.f);
				}
			}
		}
	}
}

const CStrategyGrid* CChokeOverlay::GetShownGrid() const
{
	const auto& grids = circuit->GetAllyTeam()->GetStrategyGrids();
	if (grids.empty()) {
		return nullptr;
	}
	if (typeClass < 0) {
		return grids.begin()->second.get();
	}
	auto it = grids.find(chokeMap->GetMoveClasses()[typeClass].mobileId);
	return (it != grids.end()) ? it->second.get() : nullptr;
}

void CChokeOverlay::AddLine(const AIFloat3& from, const AIFloat3& to, Colour colour, float width)
{
	Figure* figure = circuit->GetDrawer()->GetFigure();
	auto it = groups.find(colour);
	const int groupId = figure->DrawLine(from, to, width, false, 0 /* stays */, (it != groups.end()) ? it->second : 0);
	if (it == groups.end()) {
		groups[colour] = groupId;
		figure->SetColor(groupId, ColourOf(static_cast<int>(colour)), 255);
	}
	delete figure;
}

void CChokeOverlay::AddCross(const AIFloat3& pos, Colour colour, float size)
{
	AddLine(OnGround(pos.x - size, pos.z - size), OnGround(pos.x + size, pos.z + size), colour, 12.f);
	AddLine(OnGround(pos.x - size, pos.z + size), OnGround(pos.x + size, pos.z - size), colour, 12.f);
}

void CChokeOverlay::AddLabel(const AIFloat3& pos, const std::string& text)
{
	if (isLabels) {
		circuit->GetDrawer()->AddPoint(pos, text.c_str());
		labels.push_back(pos);
	}
}

AIFloat3 CChokeOverlay::OnGround(float x, float z, float lift) const
{
	AIFloat3 pos(x, 0.f, z);
	CTerrainManager::CorrectPosition(pos);
	pos.y = std::max(circuit->GetMap()->GetElevationAt(pos.x, pos.z), 0.f) + lift;
	return pos;
}

} // namespace circuit
