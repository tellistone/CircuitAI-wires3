/*
 * AllyUnit.h
 *
 *  Created on: Nov 10, 2017
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UNIT_ALLY_ALLYUNIT_H_
#define SRC_CIRCUIT_UNIT_ALLY_ALLYUNIT_H_

#include "unit/CoreUnit.h"

namespace circuit {

class CCircuitDef;
class IUnitTask;

class CAllyUnit: public ICoreUnit {
public:
	CAllyUnit(const CAllyUnit& that) = delete;
	CAllyUnit& operator=(const CAllyUnit&) = delete;
	CAllyUnit(Id unitId, springai::Unit* unit, CCircuitDef* cdef);
	virtual ~CAllyUnit();

	CCircuitDef* GetCircuitDef() const { return circuitDef; }
	IUnitTask* GetTask() const { return task; }
	const springai::AIFloat3& GetPos(int frame);
	const springai::AIFloat3& GetLastPos() const { return position; }

	// Last frame a hit of ours was seen (CCircuitAI::UnitDamaged); allies' hits aren't, so theirs stays "never"
	void SetDamagedFrame(int frame) { damagedFrame = frame; }
	int GetDamagedFrame() const { return damagedFrame; }

protected:
	CCircuitDef* circuitDef;
	IUnitTask* task;  // nullptr - ally or no handler (unable to control).

	int posFrame;
	springai::AIFloat3 position;
	int damagedFrame;
};

} // namespace circuit

#endif // SRC_CIRCUIT_UNIT_ALLY_ALLYUNIT_H_
