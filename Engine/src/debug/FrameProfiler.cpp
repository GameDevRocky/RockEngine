#include "engine/debug/FrameProfiler.hpp"
#include <cstdio>
#include <utility>

FrameProfiler& FrameProfiler::Get() {
    static FrameProfiler instance;
    return instance;
}

void FrameProfiler::Init() {
    if constexpr (!ROCKENGINE_PROFILING) return;
    const std::lock_guard lock(mutex);
    if (collecting) return;
    System::Init();
    collecting = true;
}

void FrameProfiler::Shutdown() {
    if constexpr (!ROCKENGINE_PROFILING) return;
    {
        const std::lock_guard lock(mutex);
        if (!collecting) return;
        collecting = false;
        entries = {};
        entryCount = 0;
        frames = 0;
        windowStarted = false;
    }
    System::Shutdown();
}

FrameProfiler::Scope::Scope(FrameProfiler& owner, std::string_view name)
    : profiler(&owner), section(name), start(Clock::now()) {}

FrameProfiler::Scope::~Scope() noexcept {
    if (!profiler) return;
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now() - start).count();
    try {
        profiler->Add(section, static_cast<std::uint64_t>(elapsed));
    } catch (...) {
        // Diagnostics must not throw while leaving the measured scope.
    }
}

void FrameProfiler::Record(std::string_view section, std::uint64_t micros, std::uint64_t count) {
    const std::lock_guard lock(mutex);
    if (!collecting || !windowStarted) return;
    for (std::size_t i = 0; i < entryCount; ++i) {
        Entry& entry = entries[i];
        if (entry.name != section) continue;
        entry.micros += micros;
        entry.count += count;
        return;
    }
    if (entryCount == entries.size()) return;
    Entry& entry = entries[entryCount];
    entry.name = section;
    entry.micros = micros;
    entry.count = count;
    ++entryCount;
}

void FrameProfiler::Add(std::string_view section, std::uint64_t micros) {
    if constexpr (ROCKENGINE_PROFILING) Record(section, micros, 1);
}

void FrameProfiler::Count(std::string_view section, std::uint64_t n) {
    if constexpr (ROCKENGINE_PROFILING) Record(section, 0, n);
}

void FrameProfiler::FrameBoundary() {
    if constexpr (!ROCKENGINE_PROFILING) return;
    std::unique_lock lock(mutex);
    if (!collecting) return;
    const auto now = Clock::now();
    if (!windowStarted) {
        windowStarted = true;
        windowStart = now;
        return; // The first boundary starts a frame; it doesn't complete one.
    }
    if (++frames < kReportFrames) return;

    const auto reportFrames = frames;
    const auto reportCount = entryCount;
    const auto window = now - windowStart;
    const auto report = std::exchange(entries, {});
    frames = 0;
    entryCount = 0;
    windowStart = now;
    lock.unlock();

    const double elapsedMs = std::chrono::duration<double, std::milli>(window).count();
    const double frameMs = elapsedMs / static_cast<double>(reportFrames);
    const double fps = frameMs > 0.0 ? 1000.0 / frameMs : 0.0;
    std::printf("[FrameProfiler] %llu frames | avg %.2f ms/frame (%.1f fps)\n",
                static_cast<unsigned long long>(reportFrames), frameMs, fps);
    for (std::size_t i = 0; i < reportCount; ++i) {
        const Entry& entry = report[i];
        std::printf("  %-28s avg %8.1f us/frame  (%.1f calls/frame)\n",
                    entry.name.c_str(),
                    static_cast<double>(entry.micros) / static_cast<double>(reportFrames),
                    static_cast<double>(entry.count) / static_cast<double>(reportFrames));
    }
    std::fflush(stdout);
}
