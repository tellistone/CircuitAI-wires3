/*
 * GridLink.h
 *
 *  Created on: Oct 8, 2019
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_RESOURCE_GRIDLINK_H_
#define SRC_CIRCUIT_RESOURCE_GRIDLINK_H_

namespace circuit {

class IGridLink {
protected:
	IGridLink();
public:
	virtual ~IGridLink();

	void SetBeingBuilt(bool value) { isBeingBuilt = value; isStuck = false; }
	bool IsBeingBuilt() const { return isBeingBuilt; }
	// Its queued piece has no nanoframe after economy.energy.link_stuck_sec: the linker plans past it
	void SetStuck(bool value) { isStuck = value; }
	bool IsStuck() const { return isStuck; }
	bool IsFinished() const { return isFinished; }
	void SetValid(bool value) { isValid = value; }
	bool IsValid() const { return isValid; }

protected:
	bool isBeingBuilt;
	bool isStuck;
	bool isFinished;
	bool isValid;
};

} // namespace circuit

#endif // SRC_CIRCUIT_RESOURCE_GRIDLINK_H_
