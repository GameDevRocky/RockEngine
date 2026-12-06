#include "engine/serialization/Registry.hpp"
#include "engine/serialization/Serializable.hpp"
#include <algorithm>
#include "engine/debug/Console.hpp"
#include "engine/core/RuntimeObject.hpp"
#include "Engine.hpp"

Registry* Registry::GetRuntimeRegistry() {
    auto* engine = Engine::Get();
    if (!engine) return nullptr;

    auto* container = engine->GetActiveContainer();
    if (!container) return nullptr;

    return container->FindSystem<Registry>();
}

void Registry::Register(RuntimeObject* obj) {
    if (!obj) return;
    const std::string id = obj->GetID();
    if (Find(id)) return;
    runtimeObjects.emplace(id, obj);
    BumpGeneration();
    obj->Subscribe([id](std::any data){
        auto* registry = GetRuntimeRegistry();
        if (!registry) return true;
        auto it = registry->runtimeObjects.find(id);
        if (it == registry->runtimeObjects.end()) return true;
        registry->pendingDeletes.push_back(it->second);
        registry->runtimeObjects.erase(it);
        BumpGeneration();
        return true;
    }, RuntimeObject::SHUTDOWN_EVENT);
}

void Registry::Update() {
}

void Registry::Destroy(RuntimeObject* obj) {
    if (!obj) return;
    for (auto* queued : pendingShutdowns)
        if (queued == obj) return;
    obj->MarkForDestroy();
    pendingShutdowns.push_back(obj);
}

void Registry::FlushPendingShutdowns() {
    std::vector<RuntimeObject*> toProcess;
    std::swap(toProcess, pendingShutdowns);
    for (auto* obj : toProcess) {
        if (Find<RuntimeObject>(obj->GetID()) != obj) continue;
        obj->Shutdown();
        auto it = std::find(pendingDeletes.begin(), pendingDeletes.end(), obj);
        if (it != pendingDeletes.end()) pendingDeletes.erase(it);
        delete obj;
    }
    pendingShutdowns.erase(
        std::remove_if(pendingShutdowns.begin(), pendingShutdowns.end(),
            [this](RuntimeObject* queued) {
                return std::find(pendingDeletes.begin(), pendingDeletes.end(), queued)
                    != pendingDeletes.end();
            }),
        pendingShutdowns.end());
    for (auto* obj : pendingDeletes)
        delete obj;
    pendingDeletes.clear();
    BumpGeneration();
}

void Registry::Shutdown(){
    for (auto* obj : pendingDeletes)
        delete obj;
    pendingDeletes.clear();
    auto objects = runtimeObjects;
    runtimeObjects.clear();
    BumpGeneration();
    for (auto& [key, obj] : objects){
        obj->Shutdown();
        delete obj;
    }
}

Registry* Registry::Copy(){

    Registry* registry = new Registry();
    for (auto& pair : runtimeObjects){
        auto* obj = pair.second;

        auto* copy = obj->Copy();
        registry->Register(copy);
    }
    return registry;
}

Registry* Registry::Copy(Container* container) {
    Registry* copy = this->Copy();
    for (auto& kv : copy->runtimeObjects){
        RuntimeObject* obj = kv.second;
        obj->Attach(container);
    }
    copy->Attach(container);
    return copy;
}
