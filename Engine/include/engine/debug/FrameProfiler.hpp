#pragma once
#include "engine/core/System.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#ifndef ROCKENGINE_PROFILING
#define ROCKENGINE_PROFILING 0
#endif

// Process-wide diagnostics, driven by Engine and not owned by either world.
class FrameProfiler final : public System {
public:
    static FrameProfiler& Get();

    void Init() override;
    void Update() override { FrameBoundary(); }
    void Shutdown() override;

    // The engine thread marks frame boundaries. Workers may record samples;
    // a scope contributes to the window in which it finishes recording.
    void FrameBoundary();
    void Add(std::string_view section, std::uint64_t micros);
    void Count(std::string_view section, std::uint64_t n = 1);

    class Scope {
    public:
        ~Scope() noexcept;
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        friend class FrameProfiler;
        Scope() = default;
        Scope(FrameProfiler& profiler, std::string_view section);

        FrameProfiler* profiler = nullptr;
        std::string section;
        std::chrono::steady_clock::time_point start{};
    };

    // Store the returned timer in a local variable for the scope you want to measure.
    // Otherwise, timing stops at the end of the expression.
    Scope Measure(std::string_view section) {
        if constexpr (ROCKENGINE_PROFILING) return Scope(*this, section);
        return Scope();
    }

private:
    FrameProfiler() = default;
    ~FrameProfiler() override = default;
    FrameProfiler(const FrameProfiler&) = delete;
    FrameProfiler& operator=(const FrameProfiler&) = delete;

    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kMaxSections = 32;
    static constexpr std::uint64_t kReportFrames = 120;

    struct Entry {
        std::string name;
        std::uint64_t micros = 0;
        std::uint64_t count = 0;
    };

    void Record(std::string_view section, std::uint64_t micros, std::uint64_t count);

    std::mutex mutex;
    std::array<Entry, kMaxSections> entries;
    std::size_t entryCount = 0;
    std::uint64_t frames = 0;
    Clock::time_point windowStart{};
    bool windowStarted = false;
    bool collecting = false;
};
