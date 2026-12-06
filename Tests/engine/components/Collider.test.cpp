#include <gtest/gtest.h>
#include <pybind11/embed.h>
#include <pybind11/stl.h>
#include <memory>
#include "RuntimeFixture.hpp"
#include "engine/components/Collider.hpp"
#include "engine/components/BoxCollider.hpp"
#include "engine/components/ChainCollider.hpp"
#include "engine/components/Transform.hpp"
#include "engine/core/PhysicsLayerManager.hpp"
#include "engine/core/PhysicsSystem.hpp"
#include "engine/components/RigidBody.hpp"
#include "engine/core/GameObject.hpp"

using ColliderTest = RuntimeTest;

TEST_F(ColliderTest, AddingColliderCreatesKinematicRigidBody) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* collider = new Collider();
    object->AddComponent(collider);

    RigidBody* body = object->GetComponent<RigidBody>();
    ASSERT_NE(body, nullptr);
    EXPECT_TRUE(b2Body_IsValid(body->GetBodyId()));
    EXPECT_EQ(body->GetBodyType(), b2_kinematicBody);
}

TEST_F(ColliderTest, AddingColliderReusesExistingDynamicRigidBody) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* body = new RigidBody();
    object->AddComponent(body);
    auto* collider = new Collider();
    object->AddComponent(collider);
    EXPECT_EQ(object->GetComponent<RigidBody>(), body);
    EXPECT_EQ(body->GetBodyType(), b2_dynamicBody);
    EXPECT_EQ(b2Body_GetShapeCount(body->GetBodyId()), 0);
}

TEST_F(ColliderTest, SharedPropertiesSurviveSerializationAndTriggerOnlyOnChange) {
    Collider collider;
    int centerChanges = 0;
    collider.Subscribe([&centerChanges]() { ++centerChanges; return true; }, Collider::CENTER_CHANGED_EVENT);
    collider.SetCenter({3.0f, 4.0f});
    collider.SetCenter({3.0f, 4.0f});
    collider.SetDensity(2.0f);
    collider.SetFriction(0.4f);
    collider.SetBounciness(0.2f);
    collider.SetIsSensor(true);
    EXPECT_EQ(centerChanges, 1);

    Collider restored;
    restored.Deserialize(collider.Serialize());
    EXPECT_EQ(restored.GetCenter(), glm::vec2(3.0f, 4.0f));
    EXPECT_FLOAT_EQ(restored.GetDensity(), 2.0f);
    EXPECT_FLOAT_EQ(restored.GetFriction(), 0.4f);
    EXPECT_FLOAT_EQ(restored.GetBounciness(), 0.2f);
    EXPECT_TRUE(restored.GetIsSensor());
}

TEST_F(ColliderTest, LayerOverridesSurviveCopyAndLegacyScenesLoadWithoutThem) {
    auto* layers = runtimeContainer->FindSystem<PhysicsLayerManager>();
    ASSERT_NE(layers, nullptr);
    CollisionLayerConfig config;
    config.layers.push_back({"terrain", "Terrain", 63});
    layers->SetConfig(config);
    EXPECT_EQ(layers->LayerBits("terrain"), std::uint64_t{1} << 63);

    BoxCollider collider;
    collider.Attach(runtimeContainer);
    EXPECT_TRUE(collider.SetCollisionLayer("terrain"));
    const Collider::LayerOverrides overrides{{"default"}, {"terrain"}, 5};
    EXPECT_TRUE(collider.SetLayerOverrides(overrides));
    EXPECT_FALSE(collider.SetLayerOverrides({{}, {"unknown"}, 0}));
    std::unique_ptr<BoxCollider> copy(collider.Copy());
    EXPECT_EQ(copy->GetCollisionLayer(), "terrain");
    EXPECT_EQ(copy->GetLayerOverrides(), overrides);

    BoxCollider restored;
    auto node = collider.Serialize();
    restored.Deserialize(node);
    EXPECT_EQ(restored.GetCollisionLayer(), "terrain");
    EXPECT_EQ(restored.GetLayerOverrides(), overrides);
    node.remove("collisionLayer");
    node.remove("includeLayers");
    node.remove("excludeLayers");
    node.remove("layerOverridePriority");
    BoxCollider legacy;
    ASSERT_NO_THROW(legacy.Deserialize(node));
    EXPECT_EQ(legacy.GetCollisionLayer(), "default");
    EXPECT_EQ(legacy.GetLayerOverrides(), Collider::LayerOverrides{});
}

TEST_F(ColliderTest, LayerOverridePriorityResolvesLiveContactConflicts) {
    auto* layers = runtimeContainer->FindSystem<PhysicsLayerManager>();
    auto* physics = runtimeContainer->FindSystem<PhysicsSystem>();
    ASSERT_NE(layers, nullptr);
    ASSERT_NE(physics, nullptr);
    CollisionLayerConfig config;
    config.layers.push_back({"terrain", "Terrain", 3});
    layers->SetConfig(std::move(config));
    const auto makeBox = [&](b2BodyType type) {
        auto* object = new GameObject();
        scene->AddGameObject(object);
        object->GetComponent<Transform>()->SetPosition({5000.0f, 5000.0f});
        auto* body = new RigidBody();
        body->SetBodyType(type);
        object->AddComponent(body);
        auto* collider = new BoxCollider();
        object->AddComponent(collider);
        collider->SetSize({40.0f, 40.0f});
        return collider;
    };
    auto* terrain = makeBox(b2_staticBody);
    auto* mover = makeBox(b2_dynamicBody);
    ASSERT_TRUE(terrain->SetCollisionLayer("terrain"));
    ASSERT_TRUE(terrain->SetLayerOverrides({{}, {"default"}, 1}));
    ASSERT_TRUE(mover->SetLayerOverrides({{"terrain"}, {}, 1}));
    auto* moverBody = mover->GetGameObject()->GetComponent<RigidBody>();
    b2ShapeId shape{};
    ASSERT_EQ(b2Body_GetShapes(moverBody->GetBodyId(), &shape, 1), 1);
    const auto contactCount = [&] {
        std::vector<b2ContactData> contacts(static_cast<std::size_t>(b2Shape_GetContactCapacity(shape)));
        if (contacts.empty()) return 0;
        return b2Shape_GetContactData(shape, contacts.data(), static_cast<int>(contacts.size()));
    };
    physics->Step();
    EXPECT_EQ(contactCount(), 0);

    ASSERT_TRUE(mover->SetLayerOverrides({{"terrain"}, {}, 2}));
    physics->Step();
    EXPECT_NE(contactCount(), 0);

    mover->SetEnabled(false);
    physics->Step();
    EXPECT_EQ(b2Shape_GetFilter(shape).maskBits, 0u);
    mover->SetEnabled(true);
    EXPECT_EQ(b2Shape_GetFilter(shape).maskBits, b2DefaultFilter().maskBits);
}

TEST_F(ColliderTest, CrossLayerSensorOverlapsDefaultToAllowedAndRespectExclusions) {
    auto* layers = runtimeContainer->FindSystem<PhysicsLayerManager>();
    auto* physics = runtimeContainer->FindSystem<PhysicsSystem>();
    CollisionLayerConfig config;
    config.layers.push_back({"terrain", "Terrain", 3});
    layers->SetConfig(std::move(config));
    const auto makeBox = [&](b2BodyType type) {
        auto* object = new GameObject();
        scene->AddGameObject(object);
        object->GetComponent<Transform>()->SetPosition({8100.0f, 8100.0f});
        auto* body = new RigidBody();
        body->SetBodyType(type);
        object->AddComponent(body);
        auto* collider = new BoxCollider();
        object->AddComponent(collider);
        collider->SetSize({40.0f, 40.0f});
        return collider;
    };
    auto* terrain = makeBox(b2_staticBody);
    ASSERT_TRUE(terrain->SetCollisionLayer("terrain"));
    auto* sensor = makeBox(b2_dynamicBody);
    sensor->SetIsSensor(true);
    const auto body = sensor->GetGameObject()->GetComponent<RigidBody>()->GetBodyId();
    b2Body_SetGravityScale(body, 0.0f);
    b2ShapeId shape{};
    ASSERT_EQ(b2Body_GetShapes(body, &shape, 1), 1);
    physics->Step();
    EXPECT_EQ(b2Shape_GetSensorCapacity(shape), 1);
    ASSERT_TRUE(sensor->SetLayerOverrides({{}, {"terrain"}, 0}));
    physics->Step();
    EXPECT_EQ(b2Shape_GetSensorCapacity(shape), 0);
    ASSERT_TRUE(sensor->SetLayerOverrides({}));
    physics->Step();
    EXPECT_EQ(b2Shape_GetSensorCapacity(shape), 1);
}

TEST_F(ColliderTest, ChainSegmentsKeepTheirLayerAfterRebuild) {
    auto* physics = runtimeContainer->FindSystem<PhysicsSystem>();
    auto* layers = runtimeContainer->FindSystem<PhysicsLayerManager>();
    CollisionLayerConfig config;
    config.layers.push_back({"terrain", "Terrain", 3});
    layers->SetConfig(std::move(config));
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* chain = new ChainCollider();
    object->AddComponent(chain);
    chain->SetIsLoop(true);
    chain->SetPoints({{0, 0}, {80, 0}, {80, 80}, {0, 80}});
    const auto id = object->GetComponent<RigidBody>()->GetBodyId();
    const auto checkSegments = [&](std::uint64_t expected) {
        const int count = b2Body_GetShapeCount(id);
        ASSERT_GT(count, 1);
        std::vector<b2ShapeId> shapes(static_cast<std::size_t>(count));
        ASSERT_EQ(b2Body_GetShapes(id, shapes.data(), count), count);
        for (const auto shape : shapes) EXPECT_EQ(b2Shape_GetFilter(shape).categoryBits, expected);
    };
    ASSERT_TRUE(chain->SetCollisionLayer("terrain"));
    physics->Step();
    checkSegments(8);
    chain->SetPoints({{0, 0}, {100, 0}, {100, 100}, {0, 100}});
    checkSegments(8);
    ASSERT_TRUE(chain->SetCollisionLayer("default"));
    physics->Step();
    checkSegments(1);
}

TEST_F(ColliderTest, PythonFilterEditsTargetIndividualColliderComponents) {
    namespace py = pybind11;
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* first = new BoxCollider();
    auto* second = new BoxCollider();
    object->AddComponent(first);
    object->AddComponent(second);
    py::gil_scoped_acquire lock;
    const auto domain = py::module_::import("Domain");
    const auto gameObject = domain.attr("GameObject")(object->GetID());
    const auto colliders = gameObject.attr("get_components")(domain.attr("BoxCollider")).cast<py::list>();
    ASSERT_EQ(colliders.size(), 2u);
    const auto selected = colliders[1];
    const auto componentId = selected.attr("_resolve_component_id")().cast<std::string>();
    auto* target = componentId == first->GetID() ? first : second;
    auto* other = target == first ? second : first;
    selected.attr("exclude_layers") = py::make_tuple("default");
    selected.attr("layer_override_priority") = 7;
    EXPECT_EQ(target->GetLayerOverrides().exclude, std::vector<std::string>{"default"});
    EXPECT_EQ(target->GetLayerOverrides().priority, 7);
    EXPECT_EQ(other->GetLayerOverrides(), Collider::LayerOverrides{});
    EXPECT_THROW(selected.attr("exclude_layers") = py::make_tuple("missing"), py::error_already_set);
    EXPECT_EQ(target->GetLayerOverrides().exclude, std::vector<std::string>{"default"});
}
