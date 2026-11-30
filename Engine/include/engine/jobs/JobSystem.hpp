#pragma once
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "engine/core/System.hpp"
#include "engine/jobs/Job.hpp"

class JobSystem final : public System {
public:
    static JobSystem& Get();

    void Init() override;
    void Update() override { Pump(); }
    void Shutdown() override;
    System* Copy() override { return nullptr; }
    System* Copy(Container*) override { return nullptr; }

    std::size_t MaxWorkerCount() const noexcept { return maxWorkers; }
    JobId Submit(JobDesc desc);
    bool RequestCancel(JobId id);
    void Pump();
    bool Busy() const;
    std::vector<JobStatus> SnapshotActive() const;
    std::vector<JobStatus> SnapshotInactive() const;
    void ClearInactive();

private:
    JobSystem();
    ~JobSystem() override;
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    void WorkerLoop();
    void Finish(JobRecord* rec);

    static constexpr std::size_t kInitialWorkerCount = 6;
    static constexpr int kMainSliceBudgetMs = 6;
    static constexpr int kMaxInactiveJobs = 64;

    mutable std::mutex      m_mutex;
    std::condition_variable m_cv;

    std::deque<JobRecord*> queuedJobs;
    std::vector<JobRecord*> completedJobs;
    std::vector<JobRecord*> mainThreadJobs;
    std::vector<JobRecord*> activeJobs;
    std::vector<JobRecord*> stoppedJobs;
    std::deque<JobStatus> inactiveJobs;

    const std::size_t maxWorkers;
    std::vector<std::thread> workers;
    std::size_t activeWorkers = 0;
    bool  m_stopping = false;
    bool  m_pumping  = false;
    JobId m_nextId   = 1;
};
