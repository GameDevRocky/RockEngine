#include "Engine.hpp"
#include "engine/core/TimeManager.hpp"
#include <iostream>
#include "engine/debug/Console.hpp"
#include "engine/components/ComponentRegistrars.hpp"
#include <pybind11/embed.h>
#include "engine/bindings/PythonBindings.hpp"
#include "engine/core/PhysicsSystem.hpp"
#include "engine/core/PhysicsLayerManager.hpp"
#include "engine/core/SelectionManager.hpp"
#include "engine/core/UndoSystem.hpp"
#include "engine/core/LayerManager.hpp"
#include "engine/core/TagManager.hpp"
#include "engine/core/FileWatcherSystem.hpp"
#include "engine/jobs/JobSystem.hpp"
#include "engine/utils/EngineUtils.hpp"
#include "engine/audio/AudioEngine.hpp"
#include "engine/input/GamepadService.hpp"
#include "engine/components/Camera.hpp"
#include "engine/components/Transform.hpp"
#include <chrono>
#include "engine/input/CursorManager.hpp"
#include <filesystem>
#include <cstdlib>
#include <thread>
#include <utility>

namespace py = pybind11;

namespace {
void SetPythonHome(const std::string& home) {
#if defined(_WIN32)
    _putenv_s("PYTHONHOME", home.c_str());
#else
    setenv("PYTHONHOME", home.c_str(), 1);
#endif
}

}

void Engine::SetAppMode(AppMode mode) {
   
    if (initialized) {
        std::cerr << "Engine::SetAppMode called after Init(); ignored." << std::endl;
        return;
    }
    appMode = mode;
}

void Engine::Init() {
    JobSystem::Get().Init();
    {
        const std::string bundledHome = EngineUtils::ExecutableDir() + "/python";
        std::error_code ec;
        if (std::filesystem::exists(bundledHome, ec)) {
            SetPythonHome(bundledHome);
        }
#if defined(ROCKENGINE_PYTHON_HOME)
        else if (std::filesystem::exists(ROCKENGINE_PYTHON_HOME, ec)) {
            SetPythonHome(ROCKENGINE_PYTHON_HOME);
        }
#endif
    }

    static auto* guard = new py::scoped_interpreter();
    {
        py::module_ sys = py::module_::import("sys");
        py::list path = sys.attr("path");
        for (const char* rel : { "", "Domain/sandbox/scripts", "Domain/lib" }) {
            path.attr("insert")(0, EngineUtils::GetAssetPath(rel));
        }
#if defined(ROCKENGINE_PYTHON_SITES)
        const std::string sites = ROCKENGINE_PYTHON_SITES;
        std::error_code siteEc;
        for (size_t begin = 0; begin <= sites.size(); ) {
            const size_t sep = sites.find('|', begin);
            const std::string dir = sites.substr(begin, sep - begin);
            if (!dir.empty() && std::filesystem::exists(dir, siteEc)) {
                path.attr("append")(dir);
            }
            if (sep == std::string::npos) break;
            begin = sep + 1;
        }
#endif
    }

    static auto* release = new py::gil_scoped_release();

    engine::RegisterPythonBindings();
    RegisterComponentTypes();

    editorContainer = new Container();
    editorContainer->AddSystem(new Registry());
    editorContainer->AddSystem(new TimeManager());
    editorContainer->AddSystem(new InputManager());
    editorContainer->AddSystem(new PhysicsLayerManager());
    editorContainer->AddSystem(new PhysicsSystem());
    editorContainer->AddSystem(new SceneManager());
    editorContainer->AddSystem(new SelectionManager());
    editorContainer->AddSystem(new LayerManager());
    editorContainer->AddSystem(new TagManager());
    if (IsEditor()) {
        editorContainer->AddSystem(new UndoSystem());
        editorContainer->AddSystem(new FileWatcherSystem());
    }
    editorContainer->SetMode(Container::Mode::Editor);
    editorContainer->Init();
    editorContainer->PostInit();
    activeContainer = editorContainer;
    initialized = true;
    std::cout << "Engine Initialized\n" << std::endl;
}

void Engine::PostInit(){
    AudioEngine::Get().Init();
    GamepadService::Get().Init();
}

void Engine::Update(){
    JobSystem::Get().Update();
    GamepadService::Get().Update();
    activeContainer->Update();
    AudioEngine::Get().Update();
}


void Engine::EnterPlayMode(){
    if (activeContainer == runtimeContainer) return;
    runtimeContainer = editorContainer->Copy();
    activeContainer = runtimeContainer;
    runtimeContainer->SetMode(Container::Mode::Runtime);
    runtimeContainer->Init();
    runtimeContainer->PostInit();
    
    runtimeContainer->Awake();
    runtimeContainer->Start();
    Notify(ENTER_PLAY_MODE_EVENT);
}

void Engine::ExitPlayMode(){
    if (activeContainer == editorContainer) return;
    if (auto* selection = runtimeContainer->FindSystem<SelectionManager>())
        selection->ClearSelection();

    runtimeContainer->Shutdown();
    delete runtimeContainer;
    runtimeContainer = nullptr;
    activeContainer = editorContainer;
    GamepadService::Get().StopAllRumble();
    CursorManager::Get().Reset();

    Notify(EXIT_PLAY_MODE_EVENT);
}

void Engine::PauseMode(){
    if (activeContainer->GetMode() != Container::Mode::Runtime) return;
    activeContainer->SetPaused(true);
    Notify(PAUSE_MODE_EVENT);
}

void Engine::ResumeMode(){
    if (activeContainer->GetMode() != Container::Mode::Runtime) return;
    activeContainer->SetPaused(false);
    Notify(RESUME_MODE_EVENT);
}

void Engine::StepFrame(){
    if (activeContainer->GetMode() != Container::Mode::Runtime) return;
    activeContainer->StepFrame();
}

void Engine::Shutdown() {
    JobSystem::Get().Shutdown();
    if (runtimeContainer) {
        activeContainer = runtimeContainer;
        runtimeContainer->Shutdown();
        delete runtimeContainer;
        runtimeContainer = nullptr;
    }
    activeContainer = editorContainer;
    if (editorContainer) {
        editorContainer->Shutdown();
        delete editorContainer;
        editorContainer = nullptr;
    }
    activeContainer = nullptr;

    AudioEngine::Get().Shutdown();
    GamepadService::Get().Shutdown();
}
