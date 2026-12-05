#include "engine/components/Component.hpp"
#include "engine/serialization/Registry.hpp"
#include "Engine.hpp"
#include <unordered_set>

bool Component::IsSingleton(const std::string& typeName) {
    static const std::unordered_set<std::string> kSingletons = {
        "Transform", "RigidBody", "Camera", "AudioListener", "Grid", "TileMapEditor", "TileMapRenderer",
        "TileMapCollider"
    };
    return kSingletons.count(typeName) > 0;
}

void Component::Deserialize(const YAML::Node& node){
    Serializable::Deserialize(node);
    // Guarded rather than read straight through: `.as<T>()` on a missing key throws, so a
    // component node written before either field existed -- or hand-edited, or truncated --
    // took down the whole scene load with a yaml-cpp exception instead of loading with
    // sensible defaults. `enabled` defaults true because that is a Component's own default;
    // an absent `gameobject` leaves the id empty, which GetGameObject already treats as
    // "not attached".
    if (node["gameobject"])
    {
        gameobject_id = node["gameobject"].as<std::string>();
        cachedGameObject = {};
    }
    if (node["enabled"])
        enabled = node["enabled"].as<bool>(true);
}

void Component::SetGameObject(GameObject* obj){
    if (!obj){
        std::cout << "Unable to set " << this->GetTypeName() << " Component to GameObject" << std::endl;
        return;
    }
    if (gameobject_id != obj->GetID()) cachedGameObject = {};
    this->gameobject_id = obj->GetID();
    Notify();
}

GameObject* Component::GetGameObject(){
    if (gameobject_id.empty()) return nullptr;
    if (cachedGameObject.Valid()) return cachedGameObject.Value();
    Registry* registry = container ? container->FindSystem<Registry>() : nullptr;
    if (!registry) return nullptr;
    auto* obj = registry->Find<GameObject>(gameobject_id);
    if (obj) cachedGameObject.Update(obj);
    return obj;
}

void Component::SetEnabled(bool e) {
    if (e == enabled) return;
    enabled = e;
    if (enabled){
        OnEnabled();
        Notify(Component::ENABLED_CHANGED_EVENT, enabled);
    }
    else{ 
        OnDisabled();
        Notify(Component::ENABLED_CHANGED_EVENT, enabled);
    }
}
void Component::Accept(IVisitor* v) {
    
    v->Visit(this); 
}
Component* Component::Copy(Container* container) {
    auto* copiedSerializable = static_cast<Serializable*>(this)->Copy();
    auto* copiedComponent = dynamic_cast<Component*>(copiedSerializable);
    if (copiedComponent)
        copiedComponent->Attach(container);
    return copiedComponent;
}
