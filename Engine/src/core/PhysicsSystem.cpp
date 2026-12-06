#include "engine/core/PhysicsSystem.hpp"
#include "engine/core/Container.hpp"
#include "engine/core/TimeManager.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/components/Collider.hpp"
#include "engine/core/PhysicsLayerManager.hpp"
#include "engine/serialization/Registry.hpp"
#include "engine/debug/Console.hpp"
#include <iostream>
void PhysicsSystem::Init(){
    timeManager = container->FindSystem<TimeManager>();
    
    b2WorldDef worldDef = b2DefaultWorldDef();
	worldDef.enableContinuous = true;
    // Sleep lets settled bodies drop out of the solver (and out of our
    // transform writeback) entirely; Box2D auto-wakes them on contact or when
    // a script sets a velocity/impulse.
    worldDef.enableSleep = true;
    worldDef.gravity = {0.0f, -9.8f};
    worldDef.gravity *= 1.0f; 
    worldId = b2CreateWorld(&worldDef);
    if (b2World_IsValid(worldId)) b2World_SetCustomFilterCallback(worldId, &PhysicsSystem::FilterLayerOverrides, this);
    std::cout << "PhysicsSystem: World created, valid=" << B2_IS_NON_NULL(worldId) << std::endl;
}


void PhysicsSystem::RegisterCollider(const std::string& colliderId) {
    colliderIds.insert(colliderId);
}

void PhysicsSystem::UnregisterCollider(const std::string& colliderId) {
    colliderIds.erase(colliderId);
    pendingColliderFilters.erase(colliderId);
    if (const auto entry = colliderShapeKeys.find(colliderId); entry != colliderShapeKeys.end()) {
        for (const auto key : entry->second) shapeLayerRules.erase(key);
        colliderShapeKeys.erase(entry);
    }
}

void PhysicsSystem::QueueColliderFilterUpdate(const std::string& colliderId) {
    pendingColliderFilters.insert(colliderId);
}

void PhysicsSystem::QueueAllColliderFilterUpdates() {
    pendingColliderFilters.insert(colliderIds.begin(), colliderIds.end());
}

bool PhysicsSystem::FilterLayerOverrides(b2ShapeId first, b2ShapeId second, void* context) {
    // Box2D can run this callback on workers. The snapshot is immutable during Step,
    // and the callback never queries or mutates the Box2D world or registry.
    const auto& rules = static_cast<const PhysicsSystem*>(context)->shapeLayerRules;
    const auto lookup = [&](b2ShapeId shape) {
        const auto it = rules.find(b2StoreShapeId(shape));
        return it == rules.end() ? ShapeLayerRules{} : it->second;
    };
    const auto a = lookup(first);
    const auto b = lookup(second);
    const auto decide = [](const ShapeLayerRules& owner, std::uint64_t other) {
        if (owner.exclude & other) return -1;
        if (owner.include & other) return 1;
        return 0;
    };
    const int firstDecision = decide(a, b.category);
    const int secondDecision = decide(b, a.category);
    if (firstDecision == 0) return secondDecision >= 0;
    if (secondDecision == 0 || firstDecision == secondDecision) return firstDecision > 0;
    if (a.priority == b.priority) return false;
    return (a.priority > b.priority ? firstDecision : secondDecision) > 0;
}

void PhysicsSystem::ApplyPendingCollisionFilters() {
    if (pendingColliderFilters.empty()) return;
    auto* worldRegistry = container->FindSystem<Registry>();
    const auto* layers = container->FindSystem<PhysicsLayerManager>();
    const auto bits = [layers](const std::string& id) -> std::uint64_t {
        return layers ? layers->LayerBits(id) : id == PhysicsLayerManager::DefaultId ? 1 : 0;
    };
    if (worldRegistry) for (const auto& id : pendingColliderFilters) {
        auto* collider = worldRegistry->Find<Collider>(id);
        if (!collider) continue;
        const auto filter = collider->ResolveCollisionFilter();
        const auto& overrides = collider->GetLayerOverrides();
        ShapeLayerRules rules;
        if (const auto category = bits(collider->GetCollisionLayer())) rules.category = category;
        for (const auto& layer : overrides.include) rules.include |= bits(layer);
        for (const auto& layer : overrides.exclude) rules.exclude |= bits(layer);
        rules.priority = overrides.priority;

        auto& keys = colliderShapeKeys[id];
        std::erase_if(keys, [&](std::uint64_t key) {
            if (b2Shape_IsValid(b2LoadShapeId(key))) return false;
            shapeLayerRules.erase(key);
            return true;
        });
        for (const auto shape : collider->GetCollisionShapes()) {
            if (!b2Shape_IsValid(shape)) continue;
            const auto key = b2StoreShapeId(shape);
            auto [entry, inserted] = shapeLayerRules.try_emplace(key, rules);
            const bool changed = !inserted && entry->second != rules;
            if (inserted) keys.push_back(key);
            entry->second = rules;
            const auto previous = b2Shape_GetFilter(shape);
            if (changed && filter.maskBits != 0 && previous.categoryBits == filter.categoryBits &&
                previous.maskBits == filter.maskBits && previous.groupIndex == filter.groupIndex) {
                auto reset = filter;
                reset.maskBits = 0;
                b2Shape_SetFilter(shape, reset); // Force Box2D to reconsider existing pairs.
            }
            b2Shape_SetFilter(shape, filter);
        }
    }
    pendingColliderFilters.clear();
}

void PhysicsSystem::Step() {
    if (container->GetMode() == Container::Mode::Editor) return;
    if (!B2_IS_NON_NULL(worldId)) return;

    // Scripts may edit filters during event dispatch. Refilter only before the next step.
    ApplyPendingCollisionFilters();
    b2World_Step(worldId, timeManager->FixedDeltaTime(), 4);

    b2ContactEvents contactEvents = b2World_GetContactEvents(worldId);

    for (int i = 0; i < contactEvents.beginCount; ++i) {
        b2ContactBeginTouchEvent* event = contactEvents.beginEvents + i;
        if (!b2Shape_IsValid(event->shapeIdA) || !b2Shape_IsValid(event->shapeIdB)) continue;

        b2BodyId bodyA = b2Shape_GetBody(event->shapeIdA);
        b2BodyId bodyB = b2Shape_GetBody(event->shapeIdB);

        GameObject* objA = static_cast<GameObject*>(b2Body_GetUserData(bodyA));
        GameObject* objB = static_cast<GameObject*>(b2Body_GetUserData(bodyB));

        if (objA && objB) {
            objA->OnCollisionEnter(objB);
            objB->OnCollisionEnter(objA);
        }
    }

    for (int i = 0; i < contactEvents.endCount; ++i) {
        b2ContactEndTouchEvent* event = contactEvents.endEvents + i;

        if (!b2Shape_IsValid(event->shapeIdA) || !b2Shape_IsValid(event->shapeIdB)) continue;

        b2BodyId bodyA = b2Shape_GetBody(event->shapeIdA);
        b2BodyId bodyB = b2Shape_GetBody(event->shapeIdB);

        GameObject* objA = static_cast<GameObject*>(b2Body_GetUserData(bodyA));
        GameObject* objB = static_cast<GameObject*>(b2Body_GetUserData(bodyB));

        if (objA && objB) {
            objA->OnCollisionExit(objB);
            objB->OnCollisionExit(objA);
        }
    }

    b2SensorEvents sensorEvents = b2World_GetSensorEvents(worldId);

    for (int i = 0; i < sensorEvents.beginCount; ++i) {
        b2SensorBeginTouchEvent* event = sensorEvents.beginEvents + i;

        if (!b2Shape_IsValid(event->sensorShapeId) || !b2Shape_IsValid(event->visitorShapeId)) continue;

        b2BodyId sensorBody = b2Shape_GetBody(event->sensorShapeId);
        b2BodyId visitorBody = b2Shape_GetBody(event->visitorShapeId);

        GameObject* sensorObj = static_cast<GameObject*>(b2Body_GetUserData(sensorBody));
        GameObject* visitorObj = static_cast<GameObject*>(b2Body_GetUserData(visitorBody));

        if (sensorObj && visitorObj) {
            sensorObj->OnTriggerEnter(visitorObj);
            visitorObj->OnTriggerEnter(sensorObj);
        }
    }

    for (int i = 0; i < sensorEvents.endCount; ++i) {
        b2SensorEndTouchEvent* event = sensorEvents.endEvents + i;

        if (!b2Shape_IsValid(event->sensorShapeId) || !b2Shape_IsValid(event->visitorShapeId)) continue;

        b2BodyId sensorBody = b2Shape_GetBody(event->sensorShapeId);
        b2BodyId visitorBody = b2Shape_GetBody(event->visitorShapeId);

        GameObject* sensorObj = static_cast<GameObject*>(b2Body_GetUserData(sensorBody));
        GameObject* visitorObj = static_cast<GameObject*>(b2Body_GetUserData(visitorBody));

        if (sensorObj && visitorObj) {
            sensorObj->OnTriggerExit(visitorObj);
            visitorObj->OnTriggerExit(sensorObj);
        }
    }
}

void PhysicsSystem::DestroyBody(b2BodyId bodyId){
    if (B2_IS_NON_NULL(bodyId) && B2_IS_NON_NULL(worldId)) b2DestroyBody(bodyId);
}
void PhysicsSystem::DestroyShape(b2ShapeId shapeId){
    if (B2_IS_NON_NULL(shapeId) && B2_IS_NON_NULL(worldId) && b2Shape_IsValid(shapeId))
        b2DestroyShape(shapeId, true);
}
void PhysicsSystem::DestroyJoint(b2JointId jointId){
    // b2DestroyBody already tears down every joint attached to that body, so by the
    // time a Joint component shuts down its handle may already be dead -- hence the
    // b2Joint_IsValid check rather than DestroyBody's laxer null-only guard.
    // wakeAttached=true so both bodies re-settle once the constraint disappears.
    if (B2_IS_NON_NULL(jointId) && B2_IS_NON_NULL(worldId) && b2Joint_IsValid(jointId))
        b2DestroyJoint(jointId, true);
}

void PhysicsSystem::Shutdown(){
    if (B2_IS_NON_NULL(worldId)) {
        b2DestroyWorld(worldId);
        worldId = b2_nullWorldId;
    }
}

PhysicsSystem* PhysicsSystem::Copy(){
    PhysicsSystem* copy = new PhysicsSystem();

    copy->worldId = b2_nullWorldId;
    return copy;
}
PhysicsSystem* PhysicsSystem::Copy(Container* container){
    PhysicsSystem* copy = this->Copy();
    copy->Attach(container);
    return copy;
}

b2RayResult  PhysicsSystem::CastRay(b2Vec2 origin, b2Vec2 translation, b2QueryFilter filter = b2DefaultQueryFilter()){
    b2RayResult result = b2World_CastRayClosest(worldId, origin, translation, filter);
    return result;
}