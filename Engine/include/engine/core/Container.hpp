#pragma once
#include "engine/core/Observable.hpp"
#include "engine/serialization/Registry.hpp"
#include "engine/core/TimeManager.hpp"
#include "engine/core/InputManager.hpp"
#include "engine/core/SceneManager.hpp"
#include "engine/core/RuntimeObject.hpp"

#include <algorithm>
#include <concepts>
#include <typeindex>
#include <unordered_map>
#include <vector>

class Container : public RuntimeObject {
public:
	enum class Mode {
		Editor,
		Runtime,
		Paused
	};

	explicit Container(Mode mode = Mode::Editor);
	virtual ~Container() = default;

	Mode GetMode() const { return mode; }

	void SetMode(Mode newMode) {
		if (mode == newMode)
			return;
		mode = newMode;
		Notify();
	}
	bool IsPaused() const { return paused; }
	void SetPaused(bool p) { paused = p; }
	void StepFrame();

	void Init() override;
	void PostInit() override;
	void Awake() override;
	void Start() override;
	void Update();
	void Shutdown();

	std::vector<System*> GetAllSystems(){return systems;}

	void AddSystem(System* system) {
		if (!system) return;

		systems.push_back(system);
		systemIndex[typeid(*system)] = system;
		system->Attach(this);
	}

	template <std::derived_from<System> T>
	T* FindSystem() {
		auto it = systemIndex.find(typeid(T));
		if (it != systemIndex.end())
			return static_cast<T*>(it->second);
		return nullptr;
	}
	
	// Remove an owned system outside container lifecycle callbacks.
	template <std::derived_from<System> T>
	bool RemoveSystem() {
		const std::type_index type = typeid(T);
		auto it = systemIndex.find(type);
		if (it == systemIndex.end()) return false;

		System* system = it->second;
		std::erase(systems, system);
		systemIndex.erase(it);
		// If this type was added more than once, expose the previous instance.
		for (auto previous = systems.rbegin(); previous != systems.rend(); ++previous) {
			if (std::type_index(typeid(**previous)) == type) {
				systemIndex.emplace(type, *previous);
				break;
			}
		}
		system->Shutdown();
		delete system;
		return true;
	}

	Container* Copy();

private:
    bool initialized = false;
	Mode mode = Mode::Editor;
	bool paused = false;
	std::vector<System*> systems;
	std::unordered_map<std::type_index, System*> systemIndex;

};