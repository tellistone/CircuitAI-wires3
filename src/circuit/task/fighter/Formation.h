/*
 * Formation.h
 *
 *  Created on: Nov 7, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_FORMATION_H_
#define SRC_CIRCUIT_TASK_FIGHTER_FORMATION_H_

#include "util/Defines.h"

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace circuit {

class CCircuitDef;
class CCircuitUnit;
class ISquadTask;

// One unit's move from its squad's formation (CFormation::GetOrder)
struct SFormationOrder {
	springai::AIFloat3 pos;  // walk here
	float speed;  // wanted speed; NO_SPEED_LIMIT: full speed
};

/*
 * Line formation (behaviour.json "formation"): a squad of land or sea units walking its path outside combat goes as
 * a line across the path, its rows front to back by row_order, with more rows where it has to narrow; an attack
 * group running away (fleeing, or cornered and moving to a quieter spot) too, its rows in reverse order while it walks
 * (assaults at the back) and waiting for no one. The task plans its path as before; the formation decides where along
 * and beside it each unit walks, and how fast. The travel action asks GetOrder.
 * - The line: the path the leader walks, through the leader's spot on it, and behind the spot its track. A new path
 *   that turns back by more than 120 degrees from where the line was heading drops the track, so the rows behind are
 *   laid behind the new heading (a sharp corner of the same route doesn't: it turns the heading gradually).
 * - Width: the free width across the line where it walks in the next few seconds, at most width_range x the
 *   squad's fire range. Free: ground the leader's type can walk, with no more than 1.5 x the threat on the line
 *   there (the threat map's grain), or a tenth of our own strength if more, so flanks don't step into a turret's
 *   range the path kept out of, or deeper into one it crosses. Each row shifts sideways to fit, and a slot never lies
 *   past the first spot that isn't free, seen from the line. Spacing shrinks as the squad grows, and squeezes to 0.7
 *   of that before a second row is added.
 *   With splash near (armed enemies' largest weapon area of effect or bomb blast, within their range + 600, held
 *   10 s), neighbours and rows stay at least splash_spacing x its radius apart (at most 256); rows less where the
 *   block would get deeper than the width cap, so it doesn't reach past the group radius.
 *   Below 2 columns it walks as one column of slots, each unit just behind the next (1 gap, not 3), until 2 fit
 *   again for a few seconds.
 * - Slots: rows front to back by row_order, each filled to the columns across ranks, so a mixed squad walks as wide
 *   a line as a squad of one type; a new rank still starts a row where the row it closes is over half full and that
 *   adds a row at most. Stragglers in rows of their own, behind. In a row, one pitch; units take the places left to
 *   right as they stand, then two swap places where that shortens their walks by more than half a spacing, so paths
 *   don't cross; the leader takes the middle. Matched again when units join or leave, the columns or the leader
 *   change, or the path turns back.
 * - Forming up: a line switching on (not running away) first stands, its block centred on where its units stand
 *   along the line, while they walk to their slots, until form_share of those it waits for stand in them or form_sec
 *   runs out, or a unit is in danger.
 * - Pace: the front row's centre (anchor) walks at the speed of the slowest unit in line (stragglers within the
 *   regroup distance too), and slows in proportion as the unit furthest behind its slot along the line falls behind
 *   (the leader counts even while busy), stopping when it is lead_sec behind; while an enemy is in some member's LOS
 *   (or was in the last 5 s) it slows only down to sight_pace x that speed, and running away or with a unit in
 *   danger it doesn't wait for anyone. Each unit walks to its slot a few seconds ahead, at the anchor's speed plus a
 *   catch-up term. At the path's end the line stands in its slots.
 * - Facing (face_range): once the anchor stands at the path's end, the line becomes a straight segment that points
 *   at the threat, its rows across it: the threat map read 8 ways on two rings around the block (half and all of
 *   face_range x the fire range), if it has a clear side, else the way the line came. The block turns about its own
 *   centre, its front row short of more threat than at the centre (so it doesn't step into a turret's reach). It
 *   turns only where the block fits that way (walkable behind, 2 columns wide at the front), and again only for a
 *   clear threat more than 45 degrees off, two reads a second apart; a turn back (> 120 degrees) matches slots
 *   afresh. It keeps facing across new paths that end within 256 elmos of the same end, and stops on a path
 *   elsewhere or when the line switches off. A hold's step to a spot nearby slides the facing block there as it
 *   stands, its front still the same way, where it fits (SlideBy); a hold's walk elsewhere stops facing.
 * - A unit out of its slot for 12 s straggles: full speed, and the line no longer waits for it (the squad's regroup
 *   gathers it if it falls far behind). While the line walks, one that hasn't moved 64 elmos in 30 s while out of
 *   its slot is released (ISquadTask::ReleaseStuck), the leader too.
 * - A unit allowed to jump on the move (attribute "jump") jumps along the path as before whenever its jump is ready
 *   (ITravelAction), then walks back into line. Jumps into combat and when retreating don't go through the line.
 */
class CFormation {
public:
	CFormation(ISquadTask* task);

	// Every update of the task. isActive: the squad walks the leader's path outside combat; if not, everything is
	// dropped. Lays the line out at most twice a second. outStuck: units to release
	void Update(int frame, bool isActive, std::vector<CCircuitUnit*>& outStuck);
	void Remove(CCircuitUnit* unit);  // it left the squad
	bool IsOn() const { return isOn; }  // the line is formed: its units walk to GetOrder
	bool IsAtEnd() const { return isLineToEnd && (anchorArc >= arcs.back()); }  // the front row stands at the path's end
	// Front to back row while IsOn (else 0): the leader stands up to this far from the front row
	float GetDepth() const { return isOn ? depth : 0.f; }
	// While IsOn (else 0): how far the leader's row stands behind the front row (0 in the front row)
	float GetLeaderOffset() const;
	// While IsOn: the stretch of line the group stands on to stop where it is (CAttackTask::Regroup); facing, it ends
	// where facing began, so the block keeps facing as it stands
	void GetStandPath(F3Vec& outPath) const;
	// Standing facing: the block moves by shift as it stands, its front still the same way (a hold's step to a spot
	// nearby), where it fits there; no units re-matched. outPath: the stand path there. False: not facing, or it
	// doesn't fit there (walk there instead, EndFacing)
	bool SlideBy(const springai::AIFloat3& shift, F3Vec& outPath);
	void EndFacing();  // the squad walks elsewhere: stop facing now (as on a path that ends elsewhere)
	// Takes a slot in the line (a land or sea unit, not no_formation), as AddMembers counts it
	static bool IsSlotUnit(const CCircuitDef* cdef);
	// Where the unit walks now; false: it has no slot (busy, no_formation, or the line is off): follow the path
	bool GetOrder(CCircuitUnit* unit, SFormationOrder& outOrder) const;
	// The line steers the unit and it keeps up (in line, or a straggler faster than the line): no regroup for it
	bool IsKeptUp(const CCircuitUnit* unit) const;
	bool IsSteered(const CCircuitUnit* unit) const;  // the line steers the unit (GetOrder has a slot for it)
	bool IsInSlot(const CCircuitUnit* unit) const;  // the line steers the unit and it was near its slot at the last solve

#ifdef DEBUG_VIS
	void Log() const;
#endif

private:
	struct SMember {
		float foot;  // footprint width
		float maxSpeed;
		int rank;  // row order, front first
		bool isSteered;  // walks the leader's path now (not busy, not on an order of its own): GetOrder steers it
		bool isStraggler;
		bool isInSlot;  // near its slot at the last solve
		int slotFrame;  // last time near its slot
		int moveFrame;  // progress watchdog: last time it was 64 elmos from movePos (or had nowhere to go)
		springai::AIFloat3 movePos;
		springai::AIFloat3 pos;  // this solve
		float arc;  // along the line, at the nearest point (for matching units to slots)
		float side;  // beside the line (signed)
		int row;  // its slot: row and lateral offset from the row's centre (or from the leader)
		float x;
		springai::AIFloat3 target;  // GetOrder
		float speed;
	};
	struct SRow {
		std::vector<SMember*> units;  // left to right
		float offset;  // behind the front row, along the line
		float foot;  // widest footprint (LayOut)
		float shift;  // sideways, to fit between obstacles
	};

	const SMember* FindSteered(const CCircuitUnit* unit) const;  // nullptr: the line is off, or it doesn't steer the unit

	// The steps of Update, in order
	void AddMembers(int frame);
	void MeasureMembers(int frame, const std::shared_ptr<PathInfo>& path);
	int FitColumns(int frame, float frontArc, int count, float baseSpacing, float gap);  // returns the columns that fit
	void SwitchOn(int frame, int formFrames);  // form up for formFrames at most before walking
	void Rematch(int cols);  // rows, and places by side
	void LayOut(float gap);
	void SwapPlaces(float startArc);  // after a Rematch and LayOut: uncross walks to the places
	float StartArc(bool isSwitchOn, float frontArc) const;  // the anchor before this solve's step
	float MoveAnchor(int frame, float startArc, float dt);  // returns the pace (0 while forming up)
	bool IsForming(int frame) const { return frame < formEndFrame; }  // switched on, it stands while units walk to slots
	bool IsEnemyInSight(int frame);  // an enemy in some member's LOS (or was, a few seconds ago): the line waits less
	float UpdateSplash(int frame);  // splash, re-scanned once a second
	void ShiftRows(float pace, float gap);
	void PlaceSlots(int frame, float pace, float leadSec, std::vector<CCircuitUnit*>& outStuck);
	void UpdateFacing(int frame, const springai::AIFloat3& pathEnd, float radius);  // start facing at the path's end, or turn
	void Reset();

	// The centre line: the track of the leader's spot on its path, the spot, then the path ahead; arc 0 at the spot.
	// False: the leader is more than maxWidth from its path
	bool BuildLine(const springai::AIFloat3& leaderPos, const PathInfo& path, bool isNewPath, float backLen, float aheadLen);
	// Facing: the straight line along faceDir, its end (the front row's centre) faceAhead ahead of faceCentre
	void BuildFacingLine(const springai::AIFloat3& leaderPos, float backLen);
	// Where the threat is around centre (8 ways, rings at radius / 2 and radius); false: none, or no clear side
	bool ThreatDir(const springai::AIFloat3& centre, float radius, springai::AIFloat3& outDir) const;
	// The block can stand facing dir (outAhead: how far ahead of faceCentre its front row stands)
	bool FitFacing(const springai::AIFloat3& dir, float& outAhead) const;
	void Face(const springai::AIFloat3& dir, float ahead);  // turn the block; a turn back (> 120 degrees) matches slots afresh
	void UpdateTrack(const springai::AIFloat3& pos, float keepLen);
	springai::AIFloat3 PointAt(float arc) const;
	springai::AIFloat3 AxisAt(float arc) const;  // unit vector across the line (smoothed)
	float LagAt(float arc, const springai::AIFloat3& pos) const;  // how far pos is behind the point at arc, along the line
	float Project(const springai::AIFloat3& pos, float minArc, float* outSide = nullptr) const;
	// Free distance from p along dir, up to maxDist (see the class comment); isSafe: and no more threat than at p
	float FreeDist(const springai::AIFloat3& p, const springai::AIFloat3& dir, float maxDist, int mobileTypeId,
			bool isSafe = true) const;
	// The point x beside the line at arc, no further out than the free distance on that side
	springai::AIFloat3 SlotAt(float arc, float x, int mobileTypeId) const;

	ISquadTask* task;
	std::map<CCircuitUnit*, SMember> members;  // land and sea units that take a slot
	std::vector<SRow> rows;  // front first
	std::vector<SMember*> order;  // Rematch scratch
	CCircuitUnit* leader = nullptr;  // the line is centred on it (a new one clears the track)
	SMember* leaderM = nullptr;
	bool isOn = false;
	bool isDirty = false;  // match units to slots again (members changed, or the path turned back)
	bool isFlee = false;  // the squad runs away (ISquadTask::IsFormationFlee): rows in reverse order, no waiting
	int formEndFrame = 0;  // forming up (SwitchOn) until this frame at most
	float freeThreat = 0.f;  // threat this low is free beside the line (FreeDist), set each solve
	float splashPitch = 0.f;  // neighbours and rows at least this far apart (splash_spacing x splash)
	float splash = 0.f;  // largest splash radius of armed enemies near (UpdateSplash), held SPLASH_HOLD_FRAMES
	int splashFrame = 0;  // when splash was last raised or let go
	int splashScanFrame = -FRAMES_PER_SEC;  // last scan
	int matchCols = 0;  // columns of the current match

	std::deque<springai::AIFloat3> track;  // the leader's last spots on its path, oldest first
	springai::AIFloat3 heading = ZeroVector;  // where the line headed at the last solve (Heading), for turn-backs
	bool isFacing = false;  // standing at the path's end, the line is the straight segment across faceDir
	springai::AIFloat3 faceCentre;  // the block's centre when it began facing (it turns about it)
	springai::AIFloat3 faceEnd;  // the path's end then: a new path ending near it keeps facing
	springai::AIFloat3 faceDir;  // unit vector, towards the threat
	float faceAhead = 0.f;  // the front row's centre this far along faceDir from faceCentre (half the depth, or short of threat)
	int faceFrame = 0;  // last facing evaluation
	int faceVotes = 0;  // evaluations in a row that found a clear threat far off faceDir
	F3Vec line;  // BuildLine
	std::vector<float> arcs;
	bool isLineToEnd = false;  // the line reaches the path's end
	size_t pathIndex = 0;  // the leader's segment on its path
	std::shared_ptr<PathInfo> solvedPath;  // a new path is laid out at once

	// This solve
	int solveFrame = -1;
	int sightFrame = -FRAMES_PER_SEC * 5;  // last time an enemy was in sight (IsEnemyInSight)
	float slowest = 0.f;  // the line's top speed
	float maxWidth = 0.f;
	float maxFoot = 0.f;
	float spacing = 0.f;
	float anchorArc = 0.f;  // the front row's centre on the line
	springai::AIFloat3 anchorPos;  // the same, for the next solve's line
	float heldWidth = 0.f;  // free width in use (narrows at once, widens after WIDEN_FRAMES)
	int widenFrame;
	float width = 0.f;  // of the widest row
	float depth = 0.f;  // front to back row
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_FORMATION_H_
