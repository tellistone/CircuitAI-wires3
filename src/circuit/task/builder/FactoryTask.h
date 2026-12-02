/*
 * FactoryTask.h
 *
 *  Created on: Jan 30, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FACTORYTASK_H_
#define SRC_CIRCUIT_TASK_FACTORYTASK_H_

#include "task/builder/BuilderTask.h"

#include <vector>

namespace circuit {

class CBFactoryTask: public IBuilderTask {
public:
	CBFactoryTask(ITaskManager* mgr, Priority priority,
				  CCircuitDef* buildDef, const springai::AIFloat3& position,
				  float cost, float shake, bool isPlop, int timeout);
	virtual ~CBFactoryTask();

	virtual void Start(CCircuitUnit* unit) override;
	virtual void Update() override;
protected:
	virtual void Cancel() override;

public:
	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	// Rebuild a lost factory (CFactoryManager::SLostSite): on its spot and facing, else in reach of as many of its idle
	// caretakers as it can, if the spot is safe when a constructor takes the job; else about fallback (invalid: the
	// constructor's own position)
	void SetRebuild(const springai::AIFloat3& pos, int face, const springai::AIFloat3& fallback) {
		rebuildPos = pos;
		rebuildFacing = face;
		fallbackPos = fallback;
	}

private:
	virtual void FindBuildSite(CCircuitUnit* builder, const springai::AIFloat3& pos, float searchRadius) override;

	// A mobile friendly unit, other than builder, stands in the footprint at pos (plop: it may never step aside)
	bool IsOccupied(const springai::AIFloat3& pos, int face, CCircuitUnit* builder) const;
	// Plop: give up the current site as failed and pick another
	void ReplaceSite(CCircuitUnit* unit);

	bool isPlop;
	springai::AIFloat3 rebuildPos = -RgtVector;  // invalid: not a rebuild
	int rebuildFacing = UNIT_FACING_SOUTH;
	springai::AIFloat3 fallbackPos = -RgtVector;
	unsigned nanoNeed = 0;  // rebuild site search: the idle caretakers a site must reach; 0 = any site
	int stallFrame;  // plop: frame the commander last moved (to stallPos) without a frame placed; -1 = not yet
	int checkFrame;  // plop: next stall check
	springai::AIFloat3 stallPos;
	std::vector<springai::AIFloat3> badSites;  // plop: sites where the order stalled or failed
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FACTORYTASK_H_
