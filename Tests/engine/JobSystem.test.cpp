#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "engine/jobs/JobSystem.hpp"

namespace {

using namespace std::chrono_literals;

const JobStatus* FindStatus(const std::vector<JobStatus>& jobs, JobId id) {
    for (const auto& job : jobs)
        if (job.id == id) return &job;
    return nullptr;
}

bool PumpUntilInactive(JobSystem& jobs, JobId id) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        jobs.Pump();
        if (FindStatus(jobs.SnapshotInactive(), id)) return true;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

struct Outcome {
    int cancelled = 0;
    int failed = 0;
    int finished = 0;
    bool ok = false;
    std::string error;
    std::thread::id callbackThread;
};

void TrackOutcome(JobDesc& desc, const std::shared_ptr<Outcome>& outcome) {
    desc.onCancelled = [outcome]() { ++outcome->cancelled; };
    desc.onFailed = [outcome](const std::string& error) {
        ++outcome->failed;
        outcome->error = error;
        outcome->callbackThread = std::this_thread::get_id();
    };
    desc.onFinished = [outcome](bool ok, const std::string&) {
        ++outcome->finished;
        outcome->ok = ok;
    };
}

struct JobLifetimeProbe {
    explicit JobLifetimeProbe(int& count) : liveCopies(count) { ++liveCopies; }
    JobLifetimeProbe(const JobLifetimeProbe& other) : JobLifetimeProbe(other.liveCopies) {}
    ~JobLifetimeProbe() { --liveCopies; }

    int& liveCopies;
};

enum class ShutdownPoint { BeforePump, MainStep, Completion };

int CheckShutdownReleasesJobs(ShutdownPoint point) {
    auto& jobs = JobSystem::Get();
    int runningCaptures = 0;
    int pendingCaptures = 0;
    int completions = 0;
    bool pendingRan = false;
    bool survivedShutdown = false;
    const auto stop = [&] {
        jobs.Shutdown();
        survivedShutdown = runningCaptures > 0;
    };

    {
        JobDesc running;
        running.mainStep = [probe = JobLifetimeProbe(runningCaptures), point, &stop](JobProgressSink& sink) {
            if (point == ShutdownPoint::MainStep) {
                stop();
                sink.Report(1.0f, "Main step returned from shutdown");
            }
            return false;
        };
        running.onFinished = [&](bool, const std::string&) {
            ++completions;
            if (point == ShutdownPoint::Completion) stop();
        };
        if (jobs.Submit(std::move(running)) == 0) return EXIT_FAILURE;

        JobDesc pending;
        pending.mainStep = [probe = JobLifetimeProbe(pendingCaptures), &pendingRan](JobProgressSink&) {
            pendingRan = true;
            return false;
        };
        if (jobs.Submit(std::move(pending)) == 0) return EXIT_FAILURE;
    }
    if (runningCaptures == 0 || pendingCaptures == 0) return EXIT_FAILURE;

    if (point == ShutdownPoint::BeforePump) {
        jobs.Shutdown();
    } else {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (jobs.Busy() && std::chrono::steady_clock::now() < deadline) jobs.Pump();
        if (!survivedShutdown) return EXIT_FAILURE;
    }

    const int expectedCompletions = point == ShutdownPoint::Completion ? 1 : 0;
    return runningCaptures == 0 && pendingCaptures == 0 && !pendingRan &&
        !jobs.Busy() && completions == expectedCompletions ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace

TEST(JobSystemTest, WorkerPoolRunsJobsConcurrentlyAndQueuesOverflow) {
    struct Gate {
        std::mutex mutex;
        std::condition_variable changed;
        std::size_t entered = 0;
        bool release = false;
    };
    auto gate = std::make_shared<Gate>();
    auto finished = std::make_shared<std::size_t>(0);
    auto& jobs = JobSystem::Get();
    const auto limit = jobs.MaxWorkerCount();
    ASSERT_GE(limit, 6u);

    // Block one job on every worker. Reaching the limit requires distinct workers,
    // since a worker cannot start another job until its current one returns.
    for (std::size_t i = 0; i < limit; ++i) {
        JobDesc desc;
        desc.title = "Occupy a worker";
        desc.worker = [gate](JobProgressSink&) {
            std::unique_lock<std::mutex> lock(gate->mutex);
            ++gate->entered;
            gate->changed.notify_all();
            gate->changed.wait(lock, [&] { return gate->release; });
        };
        desc.onFinished = [finished](bool ok, const std::string&) {
            EXPECT_TRUE(ok);
            ++*finished;
        };
        EXPECT_NE(jobs.Submit(std::move(desc)), 0u);
    }
    {
        std::unique_lock<std::mutex> lock(gate->mutex);
        EXPECT_TRUE(gate->changed.wait_for(lock, 5s, [&] { return gate->entered == limit; }));
    }

    JobDesc overflow;
    overflow.title = "Wait for a free worker";
    overflow.worker = [](JobProgressSink&) {};
    const auto overflowId = jobs.Submit(std::move(overflow));
    EXPECT_NE(overflowId, 0u);
    const auto active = jobs.SnapshotActive();
    if (const auto* status = FindStatus(active, overflowId)) {
        EXPECT_EQ(status->state, JobState::Queued);
    } else {
        ADD_FAILURE() << "Overflow job was not active";
    }

    {
        std::lock_guard<std::mutex> lock(gate->mutex);
        gate->release = true;
    }
    gate->changed.notify_all();
    ASSERT_TRUE(PumpUntilInactive(jobs, overflowId));
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (*finished < limit && std::chrono::steady_clock::now() < deadline) {
        jobs.Pump();
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(*finished, limit);
}

TEST(JobSystemTest, CancellationBeforeMainStepSkipsCommitAndCallsBackOnce) {
    auto& jobs = JobSystem::Get();
    auto outcome = std::make_shared<Outcome>();
    auto committed = std::make_shared<bool>(false);
    JobDesc desc;
    desc.title = "Cancel before commit";
    desc.cancellable = true;
    desc.mainStep = [committed](JobProgressSink&) { *committed = true; return false; };
    TrackOutcome(desc, outcome);
    const auto id = jobs.Submit(std::move(desc));
    ASSERT_NE(id, 0u);
    EXPECT_TRUE(jobs.RequestCancel(id));
    EXPECT_FALSE(jobs.RequestCancel(id));
    EXPECT_EQ(outcome->finished, 0);
    ASSERT_TRUE(PumpUntilInactive(jobs, id));
    jobs.Pump();

    EXPECT_FALSE(*committed);
    EXPECT_EQ(outcome->cancelled, 1);
    EXPECT_EQ(outcome->failed, 0);
    EXPECT_EQ(outcome->finished, 1);
    EXPECT_FALSE(outcome->ok);
    const auto inactive = jobs.SnapshotInactive();
    ASSERT_NE(FindStatus(inactive, id), nullptr);
    EXPECT_EQ(FindStatus(inactive, id)->state, JobState::Cancelled);
    EXPECT_FALSE(jobs.RequestCancel(id));
}

TEST(JobSystemTest, RunningWorkerObservesCancellationAndSkipsCommit) {
    struct WorkerState {
        std::atomic<bool> entered = false;
        std::atomic<bool> sawCancellation = false;
        bool committed = false;
    };
    auto state = std::make_shared<WorkerState>();
    auto outcome = std::make_shared<Outcome>();
    auto& jobs = JobSystem::Get();
    JobDesc desc;
    desc.title = "Cooperative worker";
    desc.cancellable = true;
    desc.worker = [state](JobProgressSink& sink) {
        state->entered = true;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        do {
            if (sink.IsCancellationRequested()) {
                state->sawCancellation = true;
                return;
            }
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        sink.Fail("timed out waiting for cancellation");
    };
    desc.mainStep = [state](JobProgressSink&) { state->committed = true; return false; };
    TrackOutcome(desc, outcome);
    const auto id = jobs.Submit(std::move(desc));
    ASSERT_NE(id, 0u);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!state->entered && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    EXPECT_TRUE(state->entered);
    EXPECT_TRUE(jobs.RequestCancel(id));
    ASSERT_TRUE(PumpUntilInactive(jobs, id));

    EXPECT_TRUE(state->sawCancellation);
    EXPECT_FALSE(state->committed);
    EXPECT_EQ(outcome->cancelled, 1);
    EXPECT_EQ(outcome->failed, 0);
    EXPECT_EQ(outcome->finished, 1);
}

TEST(JobSystemTest, WorkerAndMainExceptionsReportFailureOnPumpThread) {
    auto& jobs = JobSystem::Get();
    for (const bool worker : {true, false}) {
        SCOPED_TRACE(worker ? "worker" : "main step");
        auto outcome = std::make_shared<Outcome>();
        JobDesc desc;
        desc.title = "Exception handling";
        if (worker) desc.worker = [](JobProgressSink&) { throw std::runtime_error("worker error"); };
        else desc.mainStep = [](JobProgressSink&) -> bool { throw std::runtime_error("main error"); };
        TrackOutcome(desc, outcome);
        const auto id = jobs.Submit(std::move(desc));
        ASSERT_NE(id, 0u);
        ASSERT_TRUE(PumpUntilInactive(jobs, id));
        jobs.Pump();

        EXPECT_EQ(outcome->cancelled, 0);
        EXPECT_EQ(outcome->failed, 1);
        EXPECT_EQ(outcome->finished, 1);
        EXPECT_FALSE(outcome->ok);
        EXPECT_EQ(outcome->error, worker ? "worker error" : "main error");
        EXPECT_EQ(outcome->callbackThread, std::this_thread::get_id());
        const auto inactive = jobs.SnapshotInactive();
        ASSERT_NE(FindStatus(inactive, id), nullptr);
        EXPECT_EQ(FindStatus(inactive, id)->state, JobState::Failed);
        EXPECT_EQ(FindStatus(inactive, id)->error, outcome->error);
    }
}

TEST(JobSystemTest, SnapshotDoesNotKeepFinishedJobAlive) {
    auto& jobs = JobSystem::Get();
    static int liveCaptures = 0;
    JobId id;
    {
        JobDesc desc;
        desc.title = "Snapshot lifetime";
        desc.mainStep = [probe = JobLifetimeProbe(liveCaptures)](JobProgressSink& sink) {
            sink.Report(0.5f, "Work done");
            return false;
        };
        desc.onFinished = [](bool, const std::string&) { EXPECT_GT(liveCaptures, 0); };
        id = jobs.Submit(std::move(desc));
    }
    ASSERT_NE(id, 0u);
    ASSERT_GT(liveCaptures, 0);
    const auto active = jobs.SnapshotActive();
    const auto* previous = FindStatus(active, id);
    ASSERT_NE(previous, nullptr);

    ASSERT_TRUE(PumpUntilInactive(jobs, id));
    EXPECT_EQ(liveCaptures, 0);
    EXPECT_EQ(previous->state, JobState::Queued);
    EXPECT_EQ(previous->title, "Snapshot lifetime");
    EXPECT_EQ(FindStatus(jobs.SnapshotActive(), id), nullptr);

    const auto inactive = jobs.SnapshotInactive();
    const auto* finished = FindStatus(inactive, id);
    ASSERT_NE(finished, nullptr);
    EXPECT_EQ(finished->state, JobState::Succeeded);
    EXPECT_EQ(finished->label, "Work done");
}

TEST(JobSystemTest, ShutdownReleasesRecordsWithoutInterruptingTheCurrentCallback) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    for (const auto point : {ShutdownPoint::BeforePump, ShutdownPoint::MainStep, ShutdownPoint::Completion}) {
        SCOPED_TRACE(static_cast<int>(point));
        ASSERT_EXIT(std::_Exit(CheckShutdownReleasesJobs(point)), ::testing::ExitedWithCode(EXIT_SUCCESS), "");
    }
}

TEST(JobSystemTest, CannotCancelAfterMainStepStarts) {
    struct StepState { JobId id = 0; bool acceptedCancellation = true; };
    auto step = std::make_shared<StepState>();
    auto outcome = std::make_shared<Outcome>();
    auto& jobs = JobSystem::Get();
    JobDesc desc;
    desc.title = "Non-interruptible commit";
    desc.cancellable = true;
    desc.mainStep = [step](JobProgressSink&) {
        step->acceptedCancellation = JobSystem::Get().RequestCancel(step->id);
        return false;
    };
    TrackOutcome(desc, outcome);
    step->id = jobs.Submit(std::move(desc));
    ASSERT_NE(step->id, 0u);
    ASSERT_TRUE(PumpUntilInactive(jobs, step->id));
    EXPECT_FALSE(step->acceptedCancellation);
    EXPECT_EQ(outcome->cancelled, 0);
    EXPECT_EQ(outcome->finished, 1);
    EXPECT_TRUE(outcome->ok);
}
