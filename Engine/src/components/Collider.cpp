#include "engine/components/Collider.hpp"
#include "engine/components/RigidBody.hpp"
#include "engine/components/ComponentImpl.hpp"
#include "engine/core/GameObjectImpl.hpp"
#include "engine/core/PhysicsSystem.hpp"
#include "engine/core/PhysicsLayerManager.hpp"
#include "engine/debug/Console.hpp"
#include "yaml-cpp/yaml.h"
#include <algorithm>
#include <exception>

YAML::Node Collider::Serialize(){
    YAML::Node node = Component::Serialize();
    node["center"][0] = center.x;
    node["center"][1] = center.y;
    node["center"].SetStyle(YAML::EmitterStyle::Flow);
    node["isSensor"] = isSensor;
    node["density"] = density;
    node["friction"] = friction;
    node["bounciness"] = bounciness;
    node["rollingResistance"] = rollingResistance;
    node["collisionLayer"] = collisionLayer;
    if (!layerOverrides.include.empty()) node["includeLayers"] = layerOverrides.include;
    if (!layerOverrides.exclude.empty()) node["excludeLayers"] = layerOverrides.exclude;
    if (layerOverrides.priority != 0) node["layerOverridePriority"] = layerOverrides.priority;
    return node;
}

void Collider::Deserialize(const YAML::Node& node){
    Component::Deserialize(node);
    isSensor = node["isSensor"].as<bool>();
    density = node["density"].as<float>();
    friction = node["friction"].as<float>();
    bounciness = node["bounciness"].as<float>();
    rollingResistance = node["rollingResistance"].as<float>();
    collisionLayer = node["collisionLayer"].as<std::string>(PhysicsLayerManager::DefaultId);
    layerOverrides.include = node["includeLayers"].as<std::vector<std::string>>(std::vector<std::string>{});
    layerOverrides.exclude = node["excludeLayers"].as<std::vector<std::string>>(std::vector<std::string>{});
    layerOverrides.priority = node["layerOverridePriority"].as<int>(0);
    float x = node["center"][0].as<float>();
    float y = node["center"][1].as<float> ();
    center = {x, y};
    state = State::Loaded;
} 

void Collider::Init(){
    if (state >= State::Initialized) return;
    physicsSystem = container->FindSystem<PhysicsSystem>();
    if (physicsSystem) physicsSystem->RegisterCollider(GetID());
    if (!IsKnownCollisionLayer(collisionLayer))
        Console::Warn("Unknown collision layer '" + collisionLayer + "'; using Default.");
    rigidBody = GetComponent<RigidBody>();
    if (!rigidBody){
        rigidBody = this->RequireComponent<RigidBody>();
        rigidBody->SetBodyType(b2_kinematicBody);
    }

    // Our Box2D shape lives on the RigidBody's body, so when the RigidBody is
    // destroyed Box2D tears the body (and our shape) down with it — this Collider
    // must go too. Tie our lifetime to the RigidBody's shutdown rather than relying
    // on teardown order. One-shot: returns false to auto-unsubscribe.
    const std::string colliderId = GetID();
    rigidBody->Subscribe([colliderId](){
        Collider* self = Registry::FindInRuntime<Collider>(colliderId);
        if (!self) return false;
        if (GameObject* go = self->GetGameObject())
            go->RemoveComponent(self);
        return false;
    }, RuntimeObject::SHUTDOWN_EVENT);

    state = State::Initialized;
}

void Collider::PostInit(){
    if (state >= State::PostInitialized) return;
    Transform* transform = this->GetComponent<Transform>();
    cachedScale = transform->GetWorldScale();
    const std::string& id = this->GetID();
    transform->Subscribe([id](){
        auto* collider = Registry::FindInRuntime<Collider>(id);
        if (!collider) return false;
        collider->OnTransformScaleUpdate();
        return true;
    }, Transform::SCALE_CHANGED_EVENT);
    state = State::PostInitialized;
}

void Collider::SetIsSensor(bool isSensor){
    if (this->isSensor == isSensor) return; 
    this->isSensor = isSensor;
    this->CreateShape();
    this->Notify(Collider::IS_SENSOR_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

void Collider::SetCenter(glm::vec2 center){
    if (this->center == center) return; 
    this->center = center;
    this->CreateShape();
    this->Notify(Collider::CENTER_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

void Collider::SetDensity(float density){
    if (this->density == density) return;
    this->density = density;
    // While disabled the live shape is forced to 0 density (see OnDisabled) so it
    // doesn't contribute mass; don't overwrite that. `density` is still updated above
    // so OnEnabled restores the correct value.
    if (GetEnabled() && b2Shape_IsValid(shapeId)) b2Shape_SetDensity(shapeId, this->density, true);
    this->Notify(Collider::DENSITY_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

void Collider::SetBounciness(float bounciness){
    if (this->bounciness == bounciness) return; 
    this->bounciness = bounciness;
    if (b2Shape_IsValid(shapeId)) b2Shape_SetRestitution(shapeId, this->bounciness);
    this->Notify(Collider::BOUNCINESS_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

void Collider::SetFriction(float friction){
    if (this->friction == friction) return; 
    this->friction = friction;
    if (b2Shape_IsValid(shapeId)) b2Shape_SetFriction(shapeId, this->friction);
    this->Notify(Collider::FRICTION_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

void Collider::SetRollingResistance(float rollingResistance){
    if (this->rollingResistance == rollingResistance) return; 
    this->rollingResistance = rollingResistance;
    CreateShape();
    this->Notify(Collider::ROLLING_RESISTANCE_CHANGED_EVENT);
    this->Notify(Collider::CHANGED_EVENT);
}

bool Collider::IsKnownCollisionLayer(const std::string& layerId) const {
    const auto* layers = container ? container->FindSystem<PhysicsLayerManager>() : nullptr;
    return layers ? layers->FindLayer(layerId) != nullptr : layerId == PhysicsLayerManager::DefaultId;
}

bool Collider::SetCollisionLayer(const std::string& layerId) {
    if (!IsKnownCollisionLayer(layerId)) return false;
    if (collisionLayer == layerId) return true;
    collisionLayer = layerId;
    QueueCollisionFilterUpdate();
    Notify(COLLISION_LAYER_CHANGED_EVENT);
    Notify(CHANGED_EVENT);
    return true;
}

bool Collider::SetLayerOverrides(LayerOverrides overrides) {
    auto normalize = [this](std::vector<std::string>& ids) {
        if (std::any_of(ids.begin(), ids.end(), [this](const std::string& id) { return !IsKnownCollisionLayer(id); }))
            return false;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        return true;
    };
    if (!normalize(overrides.include) || !normalize(overrides.exclude)) return false;
    if (layerOverrides == overrides) return true;
    layerOverrides = std::move(overrides);
    QueueCollisionFilterUpdate();
    Notify(LAYER_OVERRIDES_CHANGED_EVENT);
    Notify(CHANGED_EVENT);
    return true;
}

void Collider::QueueCollisionFilterUpdate() {
    if (physicsSystem) physicsSystem->QueueColliderFilterUpdate(GetID());
}

b2Filter Collider::ResolveCollisionFilter() {
    if (!GetEnabled()) return {};
    auto filter = b2DefaultFilter();
    if (const auto* layers = container ? container->FindSystem<PhysicsLayerManager>() : nullptr)
        if (const auto bits = layers->LayerBits(collisionLayer)) filter.categoryBits = bits;
    // The broad phase must admit all layers so an Include override can beat an Exclude.
    return filter;
}

std::vector<b2ShapeId> Collider::GetCollisionShapes() const {
    if (b2Shape_IsValid(shapeId)) return {shapeId};
    return {};
}

void Collider::ApplyShapeFilter(b2Filter value) {
    if (b2Shape_IsValid(shapeId)) b2Shape_SetFilter(shapeId, value);
}

void Collider::CopyCollisionSettingsTo(Collider& copy) const {
    copy.collisionLayer = collisionLayer;
    copy.layerOverrides = layerOverrides;
}

void Collider::OnEnabled(){
    if (b2Shape_IsValid(shapeId)) {
        ApplyShapeFilter(ResolveCollisionFilter());
        b2Shape_SetDensity(shapeId, density, true);
    } else if (rigidBody && b2Body_IsValid(rigidBody->GetBodyId())) {
        // No shape yet: the collider was disabled when its GameObject Awoke, so
        // Awake -> CreateShape was skipped (GameObject::Awake skips disabled
        // components). This happens to anything created/duplicated while inactive
        // and activated later — e.g. an object cloned from a deactivated prefab.
        // Build the shape now on first enable instead of waiting for some later
        // edit (size/sensor/...) to rebuild it, which is why physics otherwise
        // stayed dead until a property was changed by hand.
        CreateShape();
    }
    Component::OnEnabled();
}

void Collider::OnDisabled(){
    if (b2Shape_IsValid(shapeId)) {
        b2Shape_SetFilter(shapeId, b2Filter{});
        b2Shape_SetDensity(shapeId, 0.0f, true);
    }
    Component::OnDisabled();
}

void Collider::OnTransformScaleUpdate(){
    Transform* transform = GetComponent<Transform>();
    glm::vec2 worldScale = transform->GetWorldScale();
    if (cachedScale != worldScale){
        CreateShape();
        cachedScale = worldScale;
    }

}


void Collider::Accept(IVisitor* v) {
    
    v->Visit(this); 
}

void Collider::Shutdown(){
    if (physicsSystem) {
        physicsSystem->UnregisterCollider(GetID());
        physicsSystem->DestroyShape(shapeId);
    }
    shapeId = b2_nullShapeId;
    Component::Shutdown();
}