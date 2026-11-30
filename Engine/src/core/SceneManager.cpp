#include "engine/core/SceneManager.hpp"
#include <algorithm>
#include <iostream>
#include "engine/serialization/Registry.hpp"
#include "engine/core/TimeManager.hpp"
#include "engine/core/PhysicsSystem.hpp"
#include "Engine.hpp"
#include "engine/utils/EngineUtils.hpp"
#include <filesystem>
#include <fstream>
#include "engine/debug/Console.hpp"
#include "engine/jobs/JobSystem.hpp"

using namespace EngineUtils;

namespace {

// The runtime world can disappear or be replaced while a job is pending.
// Resolve the original container by ID instead of retaining pointers to it
// or applying the result to whichever world happens to be active now.
SceneManager* FindSceneJobTarget(const std::string& containerId) {
    auto* engine = Engine::Get();
    for (auto* candidate : {engine->GetEditorContainer(), engine->GetRuntimeContainer()}) {
        if (candidate && candidate->GetID() == containerId)
            return candidate->FindSystem<SceneManager>();
    }
    return nullptr;
}

} // namespace

void SceneManager::Init(){

    registry = container->FindSystem<Registry>();
    timeManager = container->FindSystem<TimeManager>();
    physicsSystem = container->FindSystem<PhysicsSystem>();
    if (state >= State::Initialized) return ;
    for (auto* scene : GetScenes()){
        scene->Init();
    }
    state = State::Initialized;
    std::cout << "SceneManager Initialized" << std::endl;
}
void SceneManager::PostInit(){

    if (state >= State::PostInitialized) return ;
    for (auto* scene : GetScenes()){
        scene->PostInit();
    }
    state = State::PostInitialized;
    std::cout << "SceneManager Post Initialized" << std::endl;
}
void SceneManager::Awake(){

    if (state >= State::Awakened) return ;
    for (auto* scene : GetScenes()){
        scene->Awake();
    }
    state = State::Awakened;
    std::cout << "SceneManager Awakened" << std::endl;
}
void SceneManager::Start(){

    if (state >= State::Started) return ;
    for (auto* scene : GetScenes()){
        scene->Start();
    }
    state = State::Started;
    std::cout << "SceneManager Started" << std::endl;
}

void SceneManager::Update() {
    // Frozen while paused: return before touching the accumulator so no time
    // debt builds up. Rendering (Qt paintGL) and TimeManager keep running.
    if (container->IsPaused()) return;

    const float fixedDeltaTime = timeManager->FixedDeltaTime();
    const float frameTime = timeManager->DeltaTime();

    accumulator += frameTime;

    // Clamp the time debt (Unity's maximumDeltaTime): a slow frame otherwise
    // queues more substeps, making the next frame slower — a death spiral
    // (observed: 43 substeps in one frame at 200 objects). Under overload the
    // simulation runs briefly in slow-motion instead of compounding.
    constexpr int kMaxSubstepsPerFrame = 4;
    const float maxDebt = kMaxSubstepsPerFrame * fixedDeltaTime;
    if (accumulator > maxDebt) accumulator = maxDebt;

    while (accumulator >= fixedDeltaTime) {
        {
            for (auto& scene_id : scene_ids) {
                Scene* scene = registry->Find<Scene>(scene_id);
                if (!scene){
                    std::cout << "Error in Scene Manager, scene is null" << std::endl;
                    continue;
                }
                scene->FixedUpdate();
            }
        }
        physicsSystem->Step();
        accumulator -= fixedDeltaTime;
    }

    for (auto& scene_id : scene_ids) {
        Scene* scene = registry->Find<Scene>(scene_id);
        if (!scene) continue;
        scene->Update();
    }

    {
        for (auto& scene_id : scene_ids) {
            Scene* scene = registry->Find<Scene>(scene_id);
            if (!scene) continue;
            scene->LateUpdate();
        }
    }

    registry->FlushPendingShutdowns();
}

void SceneManager::StepFrame() {
    // Exactly one fixed step (FixedUpdate + physics), then one variable update.
    // The accumulator is intentionally left untouched so resuming stays clean.
    for (auto& scene_id : scene_ids) {
        Scene* scene = registry->Find<Scene>(scene_id);
        if (!scene) continue;
        scene->FixedUpdate();
    }
    physicsSystem->Step();

    for (auto& scene_id : scene_ids) {
        Scene* scene = registry->Find<Scene>(scene_id);
        if (!scene) continue;
        scene->Update();
    }

    for (auto& scene_id : scene_ids) {
        Scene* scene = registry->Find<Scene>(scene_id);
        if (!scene) continue;
        scene->LateUpdate();
    }

    registry->FlushPendingShutdowns();
}


void SceneManager::LoadScene(const std::string& file_path){
    std::string finalPath = file_path;

    std::filesystem::path p(file_path);
    if (!p.is_absolute()) {
        finalPath = GetAssetPath(file_path);
    }

    if (!std::filesystem::exists(finalPath)) {
        return;
    }

    const std::string sceneName = std::filesystem::path(finalPath).stem().string();
    const std::string containerId = container->GetID();
    auto parsed = std::make_shared<YAML::Node>();

    JobDesc desc;
    desc.title = "Loading scene: " + sceneName;
    desc.cancellable = true;

    desc.worker = [parsed, finalPath](JobProgressSink& sink) {
        if (sink.IsCancellationRequested()) return;
        sink.Report(-1.0f, "Reading " + std::filesystem::path(finalPath).filename().string());
        *parsed = YAML::LoadFile(finalPath);
    };

    desc.mainStep = [parsed, finalPath, containerId](JobProgressSink& sink) -> bool {
        auto* sm = FindSceneJobTarget(containerId);
        if (!sm) { sink.Fail("the original scene world is no longer available"); return false; }

        sink.Report(-1.0f, "Building objects");
        sm->InstallScene(*parsed, finalPath);
        return false;
    };

    JobSystem::Get().Submit(std::move(desc));
}

void SceneManager::InstallScene(const YAML::Node& root, const std::string& finalPath) {
    std::cout << "Loading scene from path: " + finalPath << std::endl;

    if (root["id"]) {
        std::string id = root["id"].as<std::string>();
        if (std::find(scene_ids.begin(), scene_ids.end(), id) != scene_ids.end()) {
            std::cout << "Scene already loaded: " + id << std::endl;
            return;
        }
    }

    Scene* scene = new Scene();
    scene->Attach(container);

    std::cout << "Deserializing scene from path: " + finalPath << std::endl;
    scene->Deserialize(root);
    scene->SetPath(finalPath);
    registry->Register(scene);
    
    std::cout << "Initializing scene from path: " + finalPath << std::endl;
    scene->Init();
    scene->PostInit();
    
    if (container->GetMode() == Container::Mode::Runtime){
        std::cout << "Awakening scene (Runtime mode): " + finalPath << std::endl;
        scene->Awake();
        scene->Start();
    }

    scene_ids.push_back(scene->GetID());
    std::cout << "Completed loading scene from path: " + finalPath << std::endl;
    Notify(LOADED_SCENE_EVENT, scene->GetID());
}


bool SceneManager::SaveScene(const std::string& scene_id, bool allowRuntimeSave) {
    if (!allowRuntimeSave && container->GetMode() != Container::Mode::Editor) {
        Console::Warn("Only able to save scene in Editor mode");
        return false;
    }

    Scene* scene = registry->Find<Scene>(scene_id);
    if (!scene) return false;

    const std::string& path = scene->GetPath();
    if (path.empty()) {
        std::cout << "Scene has no path; cannot save: " + scene_id << std::endl;
        return false;
    }

    YAML::Node node = scene->Serialize();
    std::ofstream fout(path);
    if (!fout.is_open()) {
        std::cout << "Failed to open scene file for saving: " + path << std::endl;
        return false;
    }
    fout << node;
    std::cout << "Saved scene to: " + path << std::endl;
    return true;
}

void SceneManager::RemoveScene(const std::string& scene_id) {
    auto* scene = registry->Find<Scene>(scene_id);
    if(!scene) return;

    const std::string sceneName = scene->GetName().empty() ? scene_id : scene->GetName();
    const std::string containerId = container->GetID();

    // Graph teardown and its synchronous notifications run as one main-thread
    // step. Interleaving frames with the shutdown cascade could expose stale
    // Observable handles to the editor.
    JobDesc desc;
    desc.title = "Unloading scene: " + sceneName;
    desc.cancellable = true; // Only before teardown starts.

    desc.mainStep = [scene_id, containerId](JobProgressSink& sink) -> bool {
        auto* sm = FindSceneJobTarget(containerId);
        if (!sm) { sink.Fail("the original scene world is no longer available"); return false; }
        sm->UnloadSceneNow(scene_id);
        return false;
    };

    JobSystem::Get().Submit(std::move(desc));
}

void SceneManager::UnloadSceneNow(const std::string& scene_id) {
    auto* scene = registry->Find<Scene>(scene_id);
    if(!scene) return;
    scene_ids.erase(std::remove(scene_ids.begin(), scene_ids.end(), scene_id), scene_ids.end());
    scene->Shutdown();
    Notify(REMOVED_SCENE_EVENT, scene_id);
}

std::vector<Scene*> SceneManager::GetScenes() const {
    std::vector<Scene*> scenes;
    for (auto& s_id : scene_ids){
        Scene* scene = registry->Find<Scene>(s_id);
        if (scene) scenes.push_back(scene);
    }
    return scenes;
}

void SceneManager::Shutdown(){
   
}

SceneManager* SceneManager::Copy(){
    SceneManager* copy = new SceneManager();
    copy->scene_ids = scene_ids;
    copy->accumulator = 0;
    copy->subscribers = subscribers;
    return copy;
    
}

SceneManager* SceneManager::Copy(Container* container){
    SceneManager* copy = this->Copy();
    copy->Attach(container);
    return copy;
}


