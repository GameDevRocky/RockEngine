#include "engine/core/PhysicsLayerManager.hpp"
#include "engine/debug/Console.hpp"
#include "engine/utils/EngineUtils.hpp"
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <unordered_set>

namespace {
std::uint64_t LayerBit(int bit) { return std::uint64_t{1} << bit; }
}

void PhysicsLayerManager::Init() {
    if (loaded) return;
    loaded = true;
    try {
        const auto path = EngineUtils::GetAssetPath(ConfigPath);
        if (!std::filesystem::exists(path)) return;
        const YAML::Node root = YAML::LoadFile(path);
        if (const auto entries = root["CollisionLayers"]; !entries || !entries.IsSequence())
            throw std::invalid_argument("expected a CollisionLayers sequence");
        CollisionLayerConfig candidate;
        candidate.layers.clear();
        for (const auto& row : root["CollisionLayers"])
            candidate.layers.push_back({row["id"].as<std::string>(), row["name"].as<std::string>(), row["bit"].as<int>()});
        SetConfig(std::move(candidate));
    } catch (const std::exception& error) {
        Console::Warn(std::string("Could not load collision layers: ") + error.what());
    }
}

PhysicsLayerManager* PhysicsLayerManager::Copy() {
    auto* copy = new PhysicsLayerManager();
    copy->config = config;
    copy->loaded = loaded;
    return copy;
}

PhysicsLayerManager* PhysicsLayerManager::Copy(Container* container) {
    auto* copy = Copy();
    copy->Attach(container);
    return copy;
}

const CollisionLayer* PhysicsLayerManager::FindLayer(const std::string& id) const {
    const auto it = std::find_if(config.layers.begin(), config.layers.end(),
                                 [&](const CollisionLayer& layer) { return layer.id == id; });
    return it == config.layers.end() ? nullptr : &*it;
}

std::uint64_t PhysicsLayerManager::LayerBits(const std::string& id) const {
    const auto* layer = FindLayer(id);
    return layer ? LayerBit(layer->bit) : 0;
}

std::string PhysicsLayerManager::Validate(const CollisionLayerConfig& candidate) {
    if (candidate.layers.empty() || candidate.layers.size() > MaxLayers)
        return "There must be between 1 and 64 collision layers.";
    const auto& first = candidate.layers.front();
    if (first.id != DefaultId || first.bit != 0 || first.name != "Default")
        return "Default must remain the first layer, in bit slot 0.";
    std::unordered_set<std::string> ids;
    std::unordered_set<std::string> names;
    std::uint64_t usedBits = 0;
    for (const auto& layer : candidate.layers) {
        if (layer.id.empty() || layer.name.find_first_not_of(" \t\r\n") == std::string::npos ||
            !ids.insert(layer.id).second || !names.insert(layer.name).second)
            return "Layer IDs and names must be nonempty and unique.";
        if (layer.bit < 0 || layer.bit >= MaxLayers || (usedBits & LayerBit(layer.bit)) != 0)
            return "Layer bit slots must be unique and within 0-63.";
        usedBits |= LayerBit(layer.bit);
    }
    return {};
}

YAML::Node PhysicsLayerManager::Serialize(const CollisionLayerConfig& candidate) {
    YAML::Node root;
    YAML::Node layers(YAML::NodeType::Sequence);
    for (const auto& layer : candidate.layers) {
        YAML::Node row;
        row["id"] = layer.id;
        row["name"] = layer.name;
        row["bit"] = layer.bit;
        layers.push_back(row);
    }
    root["CollisionLayers"] = layers;
    return root;
}

void PhysicsLayerManager::SetConfig(CollisionLayerConfig candidate) {
    if (const auto error = Validate(candidate); !error.empty()) throw std::invalid_argument(error);
    config = std::move(candidate);
    loaded = true;
}
