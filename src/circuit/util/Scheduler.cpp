/*
 * Scheduler.cpp
 *
 *  Created on: Aug 28, 2014
 *      Author: rlcevg
 */

#include "util/Scheduler.h"
#include "util/Utils.h"

#include <algorithm>
#include <chrono>

namespace circuit {

#define MAX_JOB_THREADS		4
#define IN_STEP_LIMIT		std::chrono::seconds(10)  // a frame stops waiting for background work after this

CMultiQueue<CScheduler::WorkTask> CScheduler::workTasks;
CMultiQueue<CScheduler::PathTask> CScheduler::pathTasks;
spring::thread CScheduler::workerThread;
std::vector<spring::thread> CScheduler::patherThreads;
int CScheduler::maxPathThreads = 1;
std::atomic<bool> CScheduler::workerRunning(false);
unsigned int CScheduler::counterInstance = 0;

CScheduler::CScheduler()
		: lastFrame(-1)
		, isProcessing(false)
		, isWorkProcess(false)
		, numPathProcess(0)
{
	if (counterInstance == 0) {
		int maxThreads = spring::thread::hardware_concurrency();
		maxPathThreads = utils::clamp(maxThreads - 2, 1, MAX_JOB_THREADS);
	}
	counterInstance++;
	isRunning = true;
}

CScheduler::~CScheduler()
{
	Release();
}

void CScheduler::ProcessInit()
{
	for (auto& task : initTasks) {
		task->Run();
	}
	// initTasks.clear();
}

void CScheduler::ProcessRelease()
{
	for (auto& task : releaseTasks) {
		task->Run();
	}

	Release();
}

void CScheduler::Release()
{
	if (!isRunning) {
		return;
	}
	isRunning = false;
	counterInstance--;

	std::weak_ptr<CScheduler>& scheduler = self;
	workTasks.RemoveAllIf([&scheduler](WorkTask& item) -> bool {
		return !scheduler.owner_before(item.scheduler) && !item.scheduler.owner_before(scheduler);
	});
	pathTasks.RemoveAllIf([&scheduler](PathTask& item) -> bool {
		return !scheduler.owner_before(item.scheduler) && !item.scheduler.owner_before(scheduler);
	});

	if (counterInstance == 0 && workerRunning.load()) {
		workerRunning = false;
		// At this point workTasks is empty. Push empty task in case worker stuck at Pop().
		workTasks.Push({self, nullptr, nullptr});
		if (workerThread.joinable()) {
			workerThread.join();
		}
		workTasks.Clear();

		for (unsigned int i = 0; i < patherThreads.size(); ++i) {
			pathTasks.Push({self, nullptr, nullptr, nullptr});
		}
		for (std::thread& t : patherThreads) {
			if (t.joinable()) {
				t.join();
			}
		}
		patherThreads.clear();
		pathTasks.Clear();
	}

	barrier.Wait([this]() { return !isWorkProcess && (numPathProcess == 0); });

	finishTasks.Clear();
	pathedTasks.Clear();
	heldFinish.clear();
	heldPathed.clear();
	dueCount.clear();  // its queued jobs were dropped above
}

void CScheduler::StartThreads()
{
	if (workerRunning.load()) {
		return;
	}
	workerRunning = true;

	workerThread = spring::thread(&CScheduler::WorkerThread);

	assert(patherThreads.empty());
	for (int i = 0; i < maxPathThreads; ++i) {
		std::thread t = spring::thread(&CScheduler::PatherThread, i);
		patherThreads.push_back(std::move(t));
	}
}

void CScheduler::RunTaskEvery(const std::shared_ptr<CGameTask>& task, int frameInterval, int frameOffset)
{
	if (frameOffset > 0) {
		RunTaskAfter(std::make_shared<CGameTask>([this, task, frameInterval]() {
			repeatTasks.push_back({task, frameInterval, lastFrame});
		}), frameOffset);
	} else {
		repeatTasks.push_back({task, frameInterval, lastFrame});
	}
}

void CScheduler::ProcessTasks(int frame)
{
	isProcessing = true;
	lastFrame = frame;

	// Process once tasks
	std::list<OnceTask>::iterator ionce = onceTasks.begin();
	while (ionce != onceTasks.end()) {
		if (ionce->frame <= frame) {
			ionce->task->Run();
			ionce = onceTasks.erase(ionce);  // alternatively, onceTasks.erase(iter++);
		} else {
			++ionce;
		}
	}

	// Process repeat tasks
	for (auto& container : repeatTasks) {
		if (frame - container.lastFrame >= container.frameInterval) {
			container.task->Run();
			container.lastFrame = frame;
		}
	}

	// Process onComplete from parallel tasks
	if (inStep.isOn) {
		ProcessInStep(frame);
	} else {
		CMultiQueue<FinishTask>::ProcessFunction process = [](FinishTask& item) {
			item.task->Run();
		};
		if (!finishTasks.PopAndProcess(process)) {  // one heavy
			pathedTasks.PopAndProcessAll([](PathedTask& item) {  // many lite
				std::shared_ptr<IPathQuery> query = item.query.lock();
				if (query != nullptr) {
					item.onComplete(query);
				}
			});
		}
	}

	// Update task queues
	if (!removeTasks.empty()) {
		for (auto& task : removeTasks) {
			onceTasks.remove({task, 0});
			repeatTasks.remove({task, 0, 0});
		}
		removeTasks.clear();
	}

	isProcessing = false;
}

void CScheduler::RunParallelTask(const std::shared_ptr<CGameTask>& task, const std::shared_ptr<CGameTask>& onComplete)
{
	StartThreads();
	const SDue due = NextDue(inStep.workFrames);
	workTasks.Push({self, task, onComplete, due.frame, due.serial});
}

void CScheduler::RunPathTask(const std::shared_ptr<IPathQuery>& query, PathFunc&& task, PathedFunc&& onComplete)
{
	StartThreads();
	const SDue due = NextDue(inStep.pathFrames);
	pathTasks.Push({self, query, std::move(task), std::move(onComplete), due.frame, due.serial});
}

void CScheduler::SetInStep(int workFrames, int pathFrames)
{
	inStep.isOn = true;
	inStep.workFrames = std::max(workFrames, 1);  // its result can't be applied before the next frame's ProcessTasks
	inStep.pathFrames = std::max(pathFrames, 1);
}

CScheduler::SInStepStats CScheduler::TakeInStepStats()
{
	SInStepStats stats = inStepStats;
	inStepStats = SInStepStats();
	return stats;
}

CScheduler::SDue CScheduler::NextDue(int frames)
{
	const unsigned int serial = ++dueSerial;
	if (!inStep.isOn) {
		return {-1, serial};
	}
	const int due = std::max({curFrame, lastFrame, 0}) + frames;
	barrier.NotifyOne([this, due]() { ++dueCount[due]; });  // before its Push: a worker may finish it at once
	return {due, serial};
}

void CScheduler::DoneDue(int due)
{
	if (due < 0) {
		return;
	}
	barrier.NotifyOne([this, due]() {
		auto it = dueCount.find(due);
		if ((it != dueCount.end()) && (--it->second <= 0)) {
			dueCount.erase(it);
		}
	});
}

void CScheduler::WaitDue(int frame)
{
	auto isDone = [this, frame]() { return dueCount.empty() || (dueCount.begin()->first > frame); };
	if (barrier.Test(isDone)) {
		return;
	}
	const auto t0 = std::chrono::steady_clock::now();
	if (!barrier.WaitFor(isDone, IN_STEP_LIMIT)) {
		// A job that never reports back must not hang the game: give up on everything due by now
		barrier.NotifyOne([this, frame]() {
			dueCount.erase(dueCount.begin(), dueCount.upper_bound(frame));
		});
		++inStepStats.timeouts;
	}
	const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
	++inStepStats.waits;
	inStepStats.sumMs += ms;
	inStepStats.maxMs = std::max(inStepStats.maxMs, ms);
}

template<typename T>
std::vector<T> CScheduler::TakeDue(std::vector<T>& held, int frame)
{
	auto it = std::stable_partition(held.begin(), held.end(), [frame](const T& item) { return item.due > frame; });
	std::vector<T> due(std::make_move_iterator(it), std::make_move_iterator(held.end()));
	held.erase(it, held.end());
	std::sort(due.begin(), due.end(), [](const T& a, const T& b) { return a.serial < b.serial; });
	return due;
}

void CScheduler::ProcessInStep(int frame)
{
	WaitDue(frame);  // every job due by this frame has its result queued now

	finishTasks.PopAndProcessAll([this](FinishTask& item) { heldFinish.push_back(item); });
	pathedTasks.PopAndProcessAll([this](PathedTask& item) { heldPathed.push_back(item); });

	// Local copies: a callback may start new work, or release this scheduler
	for (FinishTask& item : TakeDue(heldFinish, frame)) {
		item.task->Run();
	}
	for (PathedTask& item : TakeDue(heldPathed, frame)) {
		std::shared_ptr<IPathQuery> query = item.query.lock();
		if (query != nullptr) {
			item.onComplete(query);
		}
	}
}

void CScheduler::RemoveTask(const std::shared_ptr<CGameTask>& task)
{
	if (isProcessing) {
		removeTasks.push_back(task);
	} else {
		onceTasks.remove({task, 0});
		repeatTasks.remove({task, 0, 0});
	}
}

void CScheduler::WorkerThread()
{
	while (workerRunning.load()) {
		WorkTask container = workTasks.Pop();

		std::shared_ptr<CScheduler> scheduler = container.scheduler.lock();
		if (scheduler != nullptr) {
			scheduler->barrier.NotifyOne([scheduler]() { scheduler->isWorkProcess = true; });
			if (scheduler->isRunning) {

				container.task->Run();
				if (container.onComplete != nullptr) {
					scheduler->finishTasks.Push(container);
				}

			}
			scheduler->DoneDue(container.due);  // after its result is queued
			scheduler->barrier.NotifyOne([scheduler]() { scheduler->isWorkProcess = false; });
		}
	}
}

void CScheduler::PatherThread(int num)
{
	while (workerRunning.load()) {
		PathTask container = pathTasks.Pop();

		std::shared_ptr<CScheduler> scheduler = container.scheduler.lock();
		if (scheduler == nullptr) {
			continue;
		}
		std::shared_ptr<IPathQuery> query = container.query.lock();
		if (query == nullptr) {
			scheduler->DoneDue(container.due);  // dropped: nothing to wait for
			continue;
		}

		scheduler->barrier.NotifyOne([scheduler]() { scheduler->numPathProcess++; });
		if (scheduler->isRunning) {

			container.task(query, num);
			if (container.onComplete != nullptr) {
				scheduler->pathedTasks.Push(container);
			}

		}
		scheduler->DoneDue(container.due);
		scheduler->barrier.NotifyOne([scheduler]() { scheduler->numPathProcess--; });
	}
}

} // namespace circuit
