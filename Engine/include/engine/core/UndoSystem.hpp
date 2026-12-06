#pragma once
#include <chrono>
#include <deque>
#include <memory>
#include <string>
#include "engine/core/System.hpp"
#include "engine/core/Command.hpp"

class UndoSystem : public System {
public:
    static inline const Event STACK_CHANGED_EVENT = Observable::CreateEvent();

    static constexpr std::size_t kHistoryLimit = 100;

    static constexpr std::chrono::milliseconds kMergeWindow{400};

    UndoSystem() = default;
    ~UndoSystem() override = default;

    void Init() override;
    void Shutdown() override;

    UndoSystem* Copy() override;
    UndoSystem* Copy(Container* container) override;

    void Push(std::unique_ptr<Command> command);

    void Undo();
    void Redo();
    void Clear();

    bool CanUndo() const { return !m_undo.empty(); }
    bool CanRedo() const { return !m_redo.empty(); }

    std::string UndoText() const;
    std::string RedoText() const;

    void BreakMergeChain() { ++m_gestureSerial; }
    unsigned GetGestureSerial() const { return m_gestureSerial; }

    bool IsApplying() const { return m_applying; }

private:
    using Clock = std::chrono::steady_clock;

    bool TryMergeIntoTop(Command* incoming) const;

    std::deque<std::unique_ptr<Command>> m_undo;
    std::deque<std::unique_ptr<Command>> m_redo;

    bool m_applying = false;
    unsigned m_gestureSerial = 0;
    Clock::time_point m_lastPush{};
    int m_selectionSubId = -1;
};
