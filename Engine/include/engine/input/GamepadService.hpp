#pragma once
#include "engine/core/System.hpp"
#include "engine/input/GamepadTypes.hpp"
#include <cstdint>

class GamepadService : public System {
public:
    static GamepadService& Get();

    void Init() override;
    void Shutdown() override;
    bool IsInitialized() const { return m_initialized; }

    void Update() override;

    static constexpr int kMaxPads = kMaxGamepads;

    int  GetPadCount() const;
    bool IsConnected(int pad) const;
    const GamepadState& GetState(int pad) const;

    void SetApplicationFocused(bool focused);
    bool IsApplicationFocused() const { return m_focused; }

    void SetRumble(int pad, float low, float high, float durationSeconds);
    void StopRumble(int pad);
    void StopAllRumble();

    void SetLightColor(int pad, std::uint8_t r, std::uint8_t g, std::uint8_t b);
    void SetPlayerIndex(int pad, int playerIndex);

private:
    GamepadService() = default;
    ~GamepadService() override;
    GamepadService(const GamepadService&) = delete;
    GamepadService& operator=(const GamepadService&) = delete;

    void OpenPad(std::uint32_t instanceId);
    void ClosePad(std::uint32_t instanceId);
    int  SlotForInstance(std::uint32_t instanceId) const;
    void ReadPad(int slot);

    void*         m_pads[kMaxPads]      = {};
    std::uint32_t m_instanceIds[kMaxPads] = {};
    GamepadState  m_states[kMaxPads];

    GamepadState m_zeroState;

    bool m_initialized = false;
    bool m_focused     = true;
};
