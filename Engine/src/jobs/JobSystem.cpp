#include "engine/jobs/JobSystem.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <system_error>
#include <utility>

struct JobRecord {
    JobId    id = 0;
    JobDesc  desc;

    mutable std::mutex mutex;
    JobState    state = JobState::Queued;
    float       fraction = -1.0f;
    std::string label;
    std::string error;
    bool        cancellationRequested = false;

    bool CanCancel() const {
        return desc.cancellable && !cancellationRequested &&
            (state == JobState::Queued || state == JobState::RunningWorker ||
             state == JobState::WaitingForMain);
    }

    JobStatus Status() const {
        return {id, desc.title, label, fraction, state, CanCancel(), cancellationRequested, error};
    }
};

namespace {

void DeleteJobRecords(std::vector<JobRecord*>& records) {
    for (auto* rec : records) delete rec;
    records.clear();
}

template<typename Callback, typename... Args>
void InvokeJobCallback(const Callback& callback, Args&&... args) {
    if (!callback) return;
    try {
        callback(std::forward<Args>(args)...);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Job callback failed: %s\n", e.what());
    } catch (...) {
        std::fputs("Unknown exception in job callback\n", stderr);
    }
}

}

void JobProgressSink::Report(float fraction, std::string label) {
    if (!m_rec) return;
    std::lock_guard<std::mutex> lk(m_rec->mutex);
    if (m_rec->state == JobState::Failed) return;
    m_rec->fraction = fraction;
    m_rec->label    = std::move(label);
}

void JobProgressSink::Fail(std::string error) {
    if (!m_rec) return;
    std::lock_guard<std::mutex> lk(m_rec->mutex);
    m_rec->state = JobState::Failed;
    m_rec->error = std::move(error);
}

bool JobProgressSink::Failed() const {
    if (!m_rec) return false;
    std::lock_guard<std::mutex> lk(m_rec->mutex);
    return m_rec->state == JobState::Failed;
}

bool JobProgressSink::IsCancellationRequested() const {
    std::lock_guard<std::mutex> lk(m_rec->mutex);
    return m_rec->cancellationRequested;
}

JobSystem& JobSystem::Get() {
    static JobSystem instance;
    return instance;
}

JobSystem::JobSystem()
    : maxWorkers(std::max(kInitialWorkerCount,
          static_cast<std::size_t>(std::thread::hardware_concurrency()))) {}

void JobSystem::Init() {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_stopping || !workers.empty()) return;

    workers.reserve(maxWorkers);
    try {
        for (std::size_t i = 0; i < kInitialWorkerCount; ++i)
            workers.emplace_back([this]() { WorkerLoop(); });
    } catch (...) {
        lock.unlock();
        Shutdown();
        throw;
    }
    System::Init();
}

JobSystem::~JobSystem() {
    Shutdown();
}

void JobSystem::Shutdown() {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_stopping) return;
        m_stopping = true;
        for (const auto& rec : activeJobs) {
            std::lock_guard<std::mutex> recordLock(rec->mutex);
            if (rec->CanCancel()) rec->cancellationRequested = true;
        }
        queuedJobs.clear();
    }
    m_cv.notify_all();

    for (std::thread& t : workers)
        if (t.joinable()) t.join();

    std::vector<JobRecord*> discarded;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        workers.clear();
        completedJobs.clear();
        mainThreadJobs.clear();
        inactiveJobs.clear();
        if (m_pumping) stoppedJobs.swap(activeJobs);
        else discarded.swap(activeJobs);
    }
    DeleteJobRecords(discarded);
}

JobId JobSystem::Submit(JobDesc desc) {
    const bool hasWorker = static_cast<bool>(desc.worker);
    JobId id;
    {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (m_stopping) return 0;

        auto* rec = new JobRecord;
        const auto activeCount = activeJobs.size();
        try {
            rec->desc = std::move(desc);
            id = rec->id = m_nextId++;
            activeJobs.push_back(rec);
            if (hasWorker) queuedJobs.push_back(rec);
            else completedJobs.push_back(rec);
        } catch (...) {
            if (activeJobs.size() != activeCount) activeJobs.pop_back();
            lk.unlock();
            delete rec;
            throw;
        }
        if (hasWorker) {
            if (!workers.empty() && workers.size() < maxWorkers &&
                queuedJobs.size() > workers.size() - activeWorkers) {
                try {
                    workers.emplace_back([this]() { WorkerLoop(); });
                } catch (const std::system_error&) {
                }
            }
        }
    }

    if (hasWorker) m_cv.notify_one();
    return id;
}

bool JobSystem::RequestCancel(JobId id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto active = std::find_if(activeJobs.begin(), activeJobs.end(),
        [id](const auto& rec) { return rec->id == id; });
    if (active == activeJobs.end()) return false;

    auto* rec = *active;
    std::lock_guard<std::mutex> recordLock(rec->mutex);
    if (!rec->CanCancel()) return false;

    const auto queued = std::find(queuedJobs.begin(), queuedJobs.end(), rec);
    if (queued != queuedJobs.end()) {
        completedJobs.push_back(rec);
        queuedJobs.erase(queued);
    }
    rec->cancellationRequested = true;
    return true;
}

void JobSystem::WorkerLoop() {
    for (;;) {
        JobRecord* rec;
        {
            std::unique_lock<std::mutex> lk(m_mutex);
            m_cv.wait(lk, [this]() { return m_stopping || !queuedJobs.empty(); });
            if (m_stopping) return;
            rec = queuedJobs.front();
            queuedJobs.pop_front();
            ++activeWorkers;
            std::lock_guard<std::mutex> recordLock(rec->mutex);
            rec->state = JobState::RunningWorker;
        }

        JobProgressSink sink(rec);
        try {
            if (!sink.IsCancellationRequested()) rec->desc.worker(sink);
        } catch (const std::exception& e) {
            sink.Fail(e.what());
        } catch (...) {
            sink.Fail("unknown exception in job worker");
        }

        {
            std::lock_guard<std::mutex> lk(m_mutex);
            --activeWorkers;
            completedJobs.push_back(rec);
        }
    }
}

void JobSystem::Pump() {
    if (m_pumping || m_stopping) return;
    m_pumping = true;
    struct PumpScope {
        JobSystem& jobs;
        ~PumpScope() {
            DeleteJobRecords(jobs.stoppedJobs);
            jobs.m_pumping = false;
        }
    } pumpScope{*this};

    std::vector<JobRecord*> done;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        done.swap(completedJobs);
    }

    for (auto* rec : done) {
        if (m_stopping) return;
        bool needsMainStep;
        {
            std::lock_guard<std::mutex> lk(rec->mutex);
            needsMainStep = rec->desc.mainStep && rec->state != JobState::Failed &&
                !rec->cancellationRequested;
            if (needsMainStep) rec->state = JobState::WaitingForMain;
        }
        if (needsMainStep) mainThreadJobs.push_back(rec);
        else Finish(rec);
    }

    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(kMainSliceBudgetMs);
    while (!mainThreadJobs.empty() && std::chrono::steady_clock::now() < deadline) {
        auto* rec = mainThreadJobs.front();
        bool cancelled;
        {
            std::lock_guard<std::mutex> lk(rec->mutex);
            cancelled = rec->cancellationRequested;
            if (!cancelled) rec->state = JobState::RunningMain;
        }
        if (cancelled) {
            mainThreadJobs.erase(mainThreadJobs.begin());
            Finish(rec);
            continue;
        }

        JobProgressSink sink(rec);

        bool more = false;
        try {
            more = rec->desc.mainStep(sink);
        } catch (const std::exception& e) {
            sink.Fail(e.what());
        } catch (...) {
            sink.Fail("unknown exception in job main step");
        }

        if (m_stopping) return;
        if (!more || sink.Failed()) {
            mainThreadJobs.erase(mainThreadJobs.begin());
            Finish(rec);
        }
    }
}

void JobSystem::Finish(JobRecord* rec) {
    JobState state;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        std::lock_guard<std::mutex> recordLock(rec->mutex);
        if (rec->state != JobState::Failed) {
            rec->state = rec->cancellationRequested ? JobState::Cancelled : JobState::Succeeded;
            if (rec->state == JobState::Cancelled) rec->error = "Cancelled";
            else rec->fraction = 1.0f;
        }
        state = rec->state;
        inactiveJobs.push_front(rec->Status());
        if (inactiveJobs.size() > kMaxInactiveJobs) inactiveJobs.pop_back();
        const auto active = std::find(activeJobs.begin(), activeJobs.end(), rec);
        activeJobs.erase(active);
    }

    if (state == JobState::Cancelled) InvokeJobCallback(rec->desc.onCancelled);
    if (state == JobState::Failed) InvokeJobCallback(rec->desc.onFailed, rec->error);
    InvokeJobCallback(rec->desc.onFinished, state == JobState::Succeeded, rec->error);
    delete rec;
}

bool JobSystem::Busy() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return !activeJobs.empty();
}

std::vector<JobStatus> JobSystem::SnapshotInactive() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return {inactiveJobs.begin(), inactiveJobs.end()};
}

void JobSystem::ClearInactive() {
    std::lock_guard<std::mutex> lk(m_mutex);
    inactiveJobs.clear();
}

std::vector<JobStatus> JobSystem::SnapshotActive() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<JobStatus> out;
    out.reserve(activeJobs.size());
    for (const auto& rec : activeJobs) {
        std::lock_guard<std::mutex> lk(rec->mutex);
        out.push_back(rec->Status());
    }
    return out;
}
