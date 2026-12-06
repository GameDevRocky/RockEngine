#pragma once
#include "engine/core/System.hpp"
#include <box2d/box2d.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class TimeManager;

class PhysicsSystem : public System{
public:
    void Init() override;
    void Shutdown() override;
    void Step();
    void RegisterCollider(const std::string& colliderId);
    void UnregisterCollider(const std::string& colliderId);
    void QueueColliderFilterUpdate(const std::string& colliderId);
    void QueueAllColliderFilterUpdates();
    void DestroyBody(b2BodyId bodyId);
    void DestroyShape(b2ShapeId bodyId);
    void DestroyJoint(b2JointId jointId);
    b2RayResult CastRay(b2Vec2 origin, b2Vec2 translation, b2QueryFilter filter);

    b2WorldId GetWorldId() const {return worldId;}

    PhysicsSystem* Copy() override;
    PhysicsSystem* Copy(Container* container) override;

private:
    struct ShapeLayerRules {
        std::uint64_t category = 1;
        std::uint64_t include = 0;
        std::uint64_t exclude = 0;
        int priority = 0;
        bool operator==(const ShapeLayerRules&) const = default;
    };
    static bool FilterLayerOverrides(b2ShapeId first, b2ShapeId second, void* context);
    void ApplyPendingCollisionFilters();
    std::unordered_map<std::uint64_t, ShapeLayerRules> shapeLayerRules;
    std::unordered_map<std::string, std::vector<std::uint64_t>> colliderShapeKeys;
    std::unordered_set<std::string> colliderIds;
    std::unordered_set<std::string> pendingColliderFilters;
    b2WorldId worldId = b2_nullWorldId; 
    TimeManager* timeManager;


};
