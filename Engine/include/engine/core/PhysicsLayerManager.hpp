#pragma once

#include "engine/core/System.hpp"
#include <box2d/box2d.h>
#include <cstdint>
#include <string>
#include <vector>
#include <yaml-cpp/yaml.h>

struct CollisionLayer {
    std::string id;
    std::string name;
    int bit = 0;
    bool operator==(const CollisionLayer&) const = default;
};

struct CollisionLayerConfig {
    std::vector<CollisionLayer> layers{{"default", "Default", 0}};
};

class PhysicsLayerManager : public System {
public:
    static constexpr char ConfigPath[] = "Domain/lib/configs/CollisionLayerConfig.config";
    static constexpr char DefaultId[] = "default";
    static constexpr int MaxLayers = 64;

    void Init() override;
    PhysicsLayerManager* Copy() override;
    PhysicsLayerManager* Copy(Container* container) override;

    const CollisionLayerConfig& GetConfig() const { return config; }
    const CollisionLayer* FindLayer(const std::string& id) const;
    std::uint64_t LayerBits(const std::string& id) const;

    static std::string Validate(const CollisionLayerConfig& candidate);
    static YAML::Node Serialize(const CollisionLayerConfig& candidate);
    void SetConfig(CollisionLayerConfig candidate);

private:
    CollisionLayerConfig config;
    bool loaded = false;
};
