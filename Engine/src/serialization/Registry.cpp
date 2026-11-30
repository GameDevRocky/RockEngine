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
        // Undo can restore the same ID before this old instance reaches the flush.
        if (Find<RuntimeObject>(obj->GetID()) != obj) continue;
        obj->Shutdown();
        // obj itself is now in pendingDeletes (from its SHUTDOWN_EVENT); remove it
        // so we can delete it inline rather than double-freeing in the drain below.
        auto it = std::find(pendingDeletes.begin(), pendingDeletes.end(), obj);
        if (it != pendingDeletes.end()) pendingDeletes.erase(it);
        delete obj;
    }

    // A Shutdown() above can call Destroy() on a *different* object (e.g. a
    // component detached as a side effect of the bottom-up cascade). That queues
    // it in pendingShutdowns for the next flush, but its SHUTDOWN_EVENT already
    // put it in pendingDeletes — so the drain below frees it and the next flush
    // would dereference freed memory. Drop those stale entries first.
    pendingShutdowns.erase(
        std::remove_if(pendingShutdowns.begin(), pendingShutdowns.end(),
            [this](RuntimeObject* queued) {
                return std::find(pendingDeletes.begin(), pendingDeletes.end(), queued)
                       != pendingDeletes.end();
            }),
        pendingShutdowns.end());

    // Delete components (and any other children) that were shut down as a
    // side-effect of the above GameObject::Shutdown() bottom-up recursion.
    for (auto* obj : pendingDeletes)
        delete obj;
    pendingDeletes.clear();
    BumpGeneration();
}

void Registry::Shutdown(){
    // Drain any components awaiting deletion from a prior flush.
    for (auto* obj : pendingDeletes)
        delete obj;
    pendingDeletes.clear();

    // Snapshot and clear first so the SHUTDOWN_EVENT lambda is a no-op
    // (avoids erase-during-iteration and double-delete).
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
