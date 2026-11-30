#pragma once
#include <cstdint>
#include <functional>
#include <string>

using JobId = std::uint64_t;

enum class JobState {
    Queued,
    RunningWorker,
    WaitingForMain,
    RunningMain,
    Succeeded,
    Failed,
    Cancelled,
};

struct JobRecord;

class JobProgressSink {
public:
    void Report(float fraction, std::string label);
    void Fail(std::string error);
    bool Failed() const;
    bool IsCancellationRequested() const;

private:
    friend class JobSystem;
    explicit JobProgressSink(JobRecord* rec) : m_rec(rec) {}
    JobRecord* m_rec;
};

using JobWorkerFn = std::function<void(JobProgressSink&)>;
using JobMainStepFn = std::function<bool(JobProgressSink&)>;

struct JobDesc {
    std::string title;
    JobWorkerFn worker;
    JobMainStepFn mainStep;
    bool cancellable = false;
    std::function<void()> onCancelled;
    std::function<void(const std::string& error)> onFailed;
    std::function<void(bool ok, const std::string& error)> onFinished;
};

struct JobStatus {
    JobId       id = 0;
    std::string title;
    std::string label;
    float       fraction = -1.0f;
    JobState    state = JobState::Queued;
    bool        canCancel = false;
    bool        cancellationRequested = false;
    std::string error;
};
