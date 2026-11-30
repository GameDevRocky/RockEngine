#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#ifdef _WIN32
#undef CreateEvent
#endif

#include "engine/audio/AudioEngine.hpp"
#include "engine/components/AudioListener.hpp"
#include "engine/components/Camera.hpp"
#include "engine/components/Transform.hpp"
#include "engine/debug/Console.hpp"
#include <algorithm>

AudioEngine& AudioEngine::Get() {
    static AudioEngine instance;
    return instance;
}

AudioEngine::~AudioEngine() {
    Shutdown();
}

void AudioEngine::Init() {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif

    m_engine = new ma_engine();
    ma_engine_config cfg = ma_engine_config_init();
    if (ma_engine_init(&cfg, m_engine) != MA_SUCCESS) {
        Console::Alert("AudioEngine: failed to initialize the audio device");
        delete m_engine;
        m_engine = nullptr;
        return;
    }

    ma_engine_listener_set_direction(m_engine, 0, 0.0f, 0.0f, -1.0f);
    ma_engine_listener_set_world_up(m_engine, 0, 0.0f, 1.0f, 0.0f);

    m_initialized = true;
    System::Init();
}

void AudioEngine::Shutdown() {
    if (!m_initialized) return;

    for (ma_sound* s : m_oneShots) {
        ma_sound_uninit(s);
        delete s;
    }
    m_oneShots.clear();

    ma_engine_uninit(m_engine);
    delete m_engine;
    m_engine = nullptr;
    m_initialized = false;
}

void AudioEngine::Update() {
    if (!m_initialized) return;

    m_oneShots.erase(std::remove_if(m_oneShots.begin(), m_oneShots.end(),
        [](ma_sound* s) {
            if (!ma_sound_at_end(s)) return false;
            ma_sound_uninit(s);
            delete s;
            return true;
        }), m_oneShots.end());

    if (AudioListener* listener = AudioListener::GetMain()) {
        if (Transform* t = listener->GetTransform())
            SetListenerPosition(glm::vec3(t->GetWorldPosition(), 0.0f));
    } else if (Camera* cam = Camera::GetMain()) {
        if (Transform* t = cam->GetTransform())
            SetListenerPosition(glm::vec3(t->GetWorldPosition(), 0.0f));
    }
}

void AudioEngine::SetListenerPosition(const glm::vec3& worldPosition) {
    m_listenerPos = worldPosition;
    if (!m_initialized) return;
    ma_engine_listener_set_position(m_engine, 0, worldPosition.x, worldPosition.y, worldPosition.z);
}

ma_sound* AudioEngine::StartOneShot(const std::string& filePath, float volume, float pitch) {
    if (!m_initialized || filePath.empty()) return nullptr;

    ma_sound* sound = new ma_sound();
    if (ma_sound_init_from_file(m_engine, filePath.c_str(), 0, nullptr, nullptr, sound) != MA_SUCCESS) {
        Console::Alert("AudioEngine: failed to load '" + filePath + "'");
        delete sound;
        return nullptr;
    }

    ma_sound_set_volume(sound, volume);
    ma_sound_set_pitch(sound, pitch);
    ma_sound_start(sound);
    m_oneShots.push_back(sound);
    return sound;
}

void AudioEngine::PlayOneShot(const std::string& filePath, float volume, float pitch) {
    StartOneShot(filePath, volume, pitch);
}

void AudioEngine::PlayOneShotAt(const std::string& filePath, const glm::vec3& worldPosition,
                                 float spatialBlend, float volume, float pitch) {
    ma_sound* sound = StartOneShot(filePath, volume, pitch);
    if (!sound) return;

    ma_sound_set_spatialization_enabled(sound, MA_TRUE);
    ma_sound_set_attenuation_model(sound, ma_attenuation_model_linear);
    const glm::vec3 pos = glm::mix(m_listenerPos, worldPosition, std::clamp(spatialBlend, 0.0f, 1.0f));
    ma_sound_set_position(sound, pos.x, pos.y, pos.z);
}
