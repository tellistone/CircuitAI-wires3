/*
 * Scheduler.h
 *
 *  Created on: Aug 28, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UTIL_SCHEDULER_H_
#define SRC_CIRCUIT_UTIL_SCHEDULER_H_

#include "util/MultiQueue.h"
#include "util/GameTask.h"
#include "util/Defines.h"

#include "System/Threading/SpringThreading.h"

#include <functional>
#include <memory>
#include <list>
#include <map>
#include <vector>

namespace circuit {

class IPathQuery;

class Barrier {
public:
	template<typename _Predicate>
	void NotifyOne(_Predicate __p) {
		{
			std::lock_guard<spring::mutex> mlock(_mutex);
			__p();
		}
		_cond.notify_one();
	}
	template<typename _Predicate>
	void Wait(_Predicate __p) {
		std::unique_lock<spring::mutex> mlock(_mutex);
		_cond.wait(mlock, __p);
	}
	template<typename _Predicate>
	bool Test(_Predicate __p) {
		std::lock_guard<spring::mutex> mlock(_mutex);
		return __p();
	}
	// false: timed out with the predicate still false
	template<typename _Predicate, typename _Duration>
	bool WaitFor(_Predicate __p, const _Duration& __d) {
		std::unique_lock<spring::mutex> mlock(_mutex);
		return _cond.wait_for(mlock, __d, __p);
	}

private:
	spring::mutex _mutex;
	spring::condition_variable_any _cond;
};

class CScheduler {
public:
	CScheduler();
	virtual ~CScheduler();

	void Init(const std::shared_ptr<CScheduler>& thisPtr) { self = thisPtr; }
	void ProcessInit();
	void ProcessRelease();

private:
	void Release();
	void StartThreads();

public:
	using PathFunc = std::function<void (const std::shared_ptr<IPathQuery>& query, int threadNum)>;
	using PathedFunc = std::function<void (const std::shared_ptr<IPathQuery>& query)>;

	/*
	 * Add task at specified frame, or execute immediately at next frame
	 */
	void RunTaskAt(const std::shared_ptr<CGameTask>& task, int frame = 0) {
		onceTasks.push_back({task, frame});
	}

	/*
	 * Add task at frame relative to current frame
	 */
	void RunTaskAfter(const std::shared_ptr<CGameTask>& task, int frame = 0) {
		onceTasks.push_back({task, lastFrame + frame});
	}

	/*
	 * Add task at specified interval
	 */
	void RunTaskEvery(const std::shared_ptr<CGameTask>& task, int frameInterval = FRAMES_PER_SEC, int frameOffset = 0);

	/*
	 * Process queued tasks at specified frame
	 */
	void ProcessTasks(int frame);

	/*
	 * Run concurrent task, finalize on success at main thread
	 */
	void RunParallelTask(const std::shared_ptr<CGameTask>& task, const std::shared_ptr<CGameTask>& onComplete = nullptr);

	/*
	 * Run concurrent pathfinder, finalize on complete at main thread
	 */
	void RunPathTask(const std::shared_ptr<IPathQuery>& query, PathFunc&& task, PathedFunc&& onComplete = nullptr);

	/*
	 * Remove scheduled task from queue
	 */
	void RemoveTask(const std::shared_ptr<CGameTask>& task);

	/*
	 * Run task on init. Not affected by RemoveTask
	 */
	void RunOnInit(std::shared_ptr<CGameTask>&& task) {
		initTasks.push_back(task);
	}

	/*
	 * Run task on release. Not affected by RemoveTask
	 */
	void RunOnRelease(std::shared_ptr<CGameTask>&& task) {
		releaseTasks.push_back(task);
	}

	int GetMaxPathThreads() const { return maxPathThreads; }

	/*
	 * behaviour.json "in_step" (on in the shipped config): background work started at frame F is applied at frame F + workFrames,
	 * a path asked for at F is delivered at F + pathFrames, and a frame waits for any not done by then. The game
	 * slows down instead of the AI acting on old data, and the AI's timing is the same at any game speed.
	 */
	void SetInStep(int workFrames, int pathFrames);
	bool IsInStep() const { return inStep.isOn; }
	/*
	 * The frame being played, at the start of its Update (before anything there starts background work): due frames
	 * count from it. lastFrame only moves in ProcessTasks, after the ally team has started its map updates
	 */
	void SetFrame(int frame) { curFrame = frame; }
	struct SInStepStats {
		int waits = 0;  // frames that had to wait
		float sumMs = 0.f;
		float maxMs = 0.f;
		int timeouts = 0;  // waits given up after IN_STEP_LIMIT_SEC
	};
	static constexpr int IN_STEP_LIMIT_SEC = 10;  // a frame stops waiting for background work after this
	// Since the last call
	SInStepStats TakeInStepStats();

private:
	std::weak_ptr<CScheduler> self;
	int lastFrame;
	bool isProcessing;  // regular CGameTask

	bool isWorkProcess;  // parallel CGameTask
	int numPathProcess;  // parallel PathFunc
	Barrier barrier;
	std::atomic<bool> isRunning;  // parallel

	struct SInStep {
		bool isOn = false;
		int workFrames = 1;
		int pathFrames = 1;
	} inStep;
	int curFrame = -1;
	unsigned int dueSerial = 0;  // the order jobs were asked for
	std::map<int, int> dueCount;  // in step: jobs not done yet, by due frame (under barrier's mutex)
	SInStepStats inStepStats;
	struct SDue {  // carried by a job and its result
		SDue(int frame = -1, unsigned int serial = 0) : frame(frame), serial(serial) {}
		int frame;  // in step: the frame its result is applied at; -1: apply when done
		unsigned int serial;  // the order it was asked for
	};
	SDue NextDue(int frames);
	void DoneDue(int due);  // any thread
	void WaitDue(int frame);
	void ProcessInStep(int frame);
	// Moves the items due by frame out of held, in the order they were asked for
	template<typename T> static std::vector<T> TakeDue(std::vector<T>& held, int frame);

	struct BaseContainer {
		BaseContainer(const std::shared_ptr<CGameTask>& task) : task(task) {}
		std::shared_ptr<CGameTask> task;
		bool operator==(const BaseContainer& other) const {
			return task == other.task;
		}
	};
	struct OnceTask: public BaseContainer {
		OnceTask(const std::shared_ptr<CGameTask>& task, int frame)
			: BaseContainer(task), frame(frame) {}
		int frame;
	};
	std::list<OnceTask> onceTasks;

	struct RepeatTask: public BaseContainer {
		RepeatTask(const std::shared_ptr<CGameTask>& task, int frameInterval, int lastFrame)
			: BaseContainer(task), frameInterval(frameInterval), lastFrame(lastFrame) {}
		int frameInterval;
		int lastFrame;
	};
	std::list<RepeatTask> repeatTasks;

	std::vector<std::shared_ptr<CGameTask>> removeTasks;

	struct WorkTask: public BaseContainer {
		WorkTask(const std::weak_ptr<CScheduler>& scheduler, const std::shared_ptr<CGameTask>& task,
				 const std::shared_ptr<CGameTask>& onComplete, SDue due = SDue())
			: BaseContainer(task), onComplete(onComplete), scheduler(scheduler), due(due) {}
		std::shared_ptr<CGameTask> onComplete;
		std::weak_ptr<CScheduler> scheduler;
		SDue due;
	};
	static CMultiQueue<WorkTask> workTasks;

	struct FinishTask: public BaseContainer {
		FinishTask(const std::shared_ptr<CGameTask>& task)
			: BaseContainer(task) {}
		FinishTask(const WorkTask& workTask)
			: BaseContainer(workTask.onComplete), due(workTask.due) {}
		SDue due;
	};
	std::vector<FinishTask> heldFinish;  // in step: done, not due yet
	CMultiQueue<FinishTask> finishTasks;  // onComplete

	struct PathTask {
		PathTask(const std::weak_ptr<CScheduler>& scheduler, const std::shared_ptr<IPathQuery>& query,
				PathFunc&& task, PathedFunc&& onComplete, SDue due = SDue())
			: scheduler(scheduler), query(query), task(std::move(task)), onComplete(std::move(onComplete)), due(due) {}
		std::weak_ptr<CScheduler> scheduler;
		std::weak_ptr<IPathQuery> query;
		PathFunc task;
		PathedFunc onComplete;
		SDue due;
	};
	static CMultiQueue<PathTask> pathTasks;

	struct PathedTask {
		PathedTask(PathedFunc&& func)
			: onComplete(std::move(func)) {}
		PathedTask(const PathTask& pathTask)
			: query(pathTask.query), onComplete(std::move(pathTask.onComplete)), due(pathTask.due) {}
		std::weak_ptr<IPathQuery> query;
		PathedFunc onComplete;
		SDue due;
	};
	std::vector<PathedTask> heldPathed;  // in step: done, not due yet
	CMultiQueue<PathedTask> pathedTasks;  // onComplete

	std::vector<std::shared_ptr<CGameTask>> initTasks;
	std::vector<std::shared_ptr<CGameTask>> releaseTasks;

	static spring::thread workerThread;
	static std::vector<spring::thread> patherThreads;
	static int maxPathThreads;
	static std::atomic<bool> workerRunning;
	static unsigned int counterInstance;

	static void WorkerThread();
	static void PatherThread(int num);
};

} // namespace circuit

#endif // SRC_CIRCUIT_UTIL_SCHEDULER_H_
