#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <box2d/base.h>
#include <box2d/box2d.h>

#include "Engine.hpp"
#include "engine/components/RigidBody.hpp"
#include "engine/core/PhysicsSystem.hpp"
#include "engine/core/SceneManager.hpp"
#include "engine/jobs/JobSystem.hpp"
#include "engine/serialization/Registry.hpp"

namespace {

constexpr char kEditorScene[] = "memory-editor-scene";
constexpr char kRuntimeScene[] = "memory-runtime-scene";

bool DrainJobs() {
    using namespace std::chrono_literals;
    auto& jobs = JobSystem::Get();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (jobs.Busy() && std::chrono::steady_clock::now() < deadline) {
        jobs.Pump();
        if (jobs.Busy()) std::this_thread::sleep_for(1ms);
    }
    return !jobs.Busy();
}

struct LifetimeProbe {
    std::string id;
    std::weak_ptr<int> lifetime;
};

std::vector<LifetimeProbe> ObserveSceneObjects(Registry& registry, std::string_view prefix) {
    constexpr const char* suffixes[] = {
        "-scene", "-root", "-other", "-root-transform", "-other-transform",
        "-root-body", "-root-collider",
    };
    std::vector<LifetimeProbe> probes;
    for (const auto* suffix : suffixes) {
        auto id = std::string(prefix) + suffix;
        auto* object = registry.Find(id);
        EXPECT_NE(object, nullptr) << id;
        if (!object) continue;
        const auto token = std::make_shared<int>(0);
        object->Subscribe([token] { return true; });
        probes.push_back({id, token});
    }
    return probes;
}

void ExpectReleased(const std::vector<LifetimeProbe>& probes) {
    for (const auto& probe : probes) {
        EXPECT_TRUE(probe.lifetime.expired()) << probe.id;
    }
}

void LoadScene(SceneManager& scenes, Registry& registry, const char* file, const char* id) {
    const auto path = std::filesystem::path(PROJECT_ROOT) / "Tests" / "mocks" / file;
    ASSERT_TRUE(std::filesystem::is_regular_file(path)) << path.string();
    scenes.LoadScene(path.string());
    ASSERT_TRUE(DrainJobs()) << "Timed out loading " << id;
    ASSERT_NE(registry.Find<Scene>(id), nullptr) << id;
}

class SceneMemoryTest : public ::testing::Test {
protected:
    Engine* engine = Engine::Get();
    SceneManager* editorScenes = nullptr;
    Registry* editorRegistry = nullptr;
    b2WorldId editorWorld = b2_nullWorldId;

    void SetUp() override {
        auto* editor = engine->GetEditorContainer();
        ASSERT_NE(editor, nullptr);
        ASSERT_EQ(engine->GetActiveContainer(), editor);
        ASSERT_EQ(engine->GetRuntimeContainer(), nullptr);
        editorScenes = editor->FindSystem<SceneManager>();
        editorRegistry = editor->FindSystem<Registry>();
        auto* physics = editor->FindSystem<PhysicsSystem>();
        ASSERT_NE(editorScenes, nullptr);
        ASSERT_NE(editorRegistry, nullptr);
        ASSERT_NE(physics, nullptr);
        editorWorld = physics->GetWorldId();
        ASSERT_TRUE(b2World_IsValid(editorWorld));
    }

    void TearDown() override {
        if (!editorRegistry || !editorScenes) return;
        ASSERT_TRUE(DrainJobs()) << "Timed out draining jobs before cleanup";
        if (engine->GetRuntimeContainer()) engine->ExitPlayMode();
        editorScenes->UnloadSceneNow(kEditorScene);
        editorRegistry->FlushPendingShutdowns();
    }

    void RunCycle();
};

void SceneMemoryTest::RunCycle() {
    ASSERT_NO_FATAL_FAILURE(LoadScene(*editorScenes, *editorRegistry, "memory-editor.scene", kEditorScene));
    auto* editorScene = editorRegistry->Find<Scene>(kEditorScene);
    const auto editorProbes = ObserveSceneObjects(*editorRegistry, "memory-editor");
    auto* editorBody = editorRegistry->Find<RigidBody>("memory-editor-root-body");
    ASSERT_NE(editorBody, nullptr);
    const auto editorBodyId = editorBody->GetBodyId();
    ASSERT_TRUE(b2Body_IsValid(editorBodyId));
    EXPECT_EQ(b2Body_GetShapeCount(editorBodyId), 0);

    engine->EnterPlayMode();
    auto* runtime = engine->GetRuntimeContainer();
    ASSERT_NE(runtime, nullptr);
    ASSERT_EQ(engine->GetActiveContainer(), runtime);
    auto* runtimeScenes = runtime->FindSystem<SceneManager>();
    auto* runtimeRegistry = runtime->FindSystem<Registry>();
    auto* runtimePhysics = runtime->FindSystem<PhysicsSystem>();
    ASSERT_NE(runtimeScenes, nullptr);
    ASSERT_NE(runtimeRegistry, nullptr);
    ASSERT_NE(runtimePhysics, nullptr);
    const auto runtimeWorld = runtimePhysics->GetWorldId();
    ASSERT_TRUE(b2World_IsValid(runtimeWorld));
    auto* copiedScene = runtimeRegistry->Find<Scene>(kEditorScene);
    ASSERT_NE(copiedScene, nullptr);
    ASSERT_NE(copiedScene, editorScene);
    const auto copiedProbes = ObserveSceneObjects(*runtimeRegistry, "memory-editor");
    auto* copiedBody = runtimeRegistry->Find<RigidBody>("memory-editor-root-body");
    ASSERT_NE(copiedBody, nullptr);
    const auto copiedBodyId = copiedBody->GetBodyId();
    ASSERT_TRUE(b2Body_IsValid(copiedBodyId));
    EXPECT_EQ(b2Body_GetShapeCount(copiedBodyId), 1);

    ASSERT_NO_FATAL_FAILURE(LoadScene(*runtimeScenes, *runtimeRegistry, "memory-runtime.scene", kRuntimeScene));
    const auto runtimeProbes = ObserveSceneObjects(*runtimeRegistry, "memory-runtime");
    auto* runtimeBody = runtimeRegistry->Find<RigidBody>("memory-runtime-root-body");
    ASSERT_NE(runtimeBody, nullptr);
    const auto runtimeBodyId = runtimeBody->GetBodyId();
    ASSERT_TRUE(b2Body_IsValid(runtimeBodyId));
    EXPECT_EQ(b2Body_GetShapeCount(runtimeBodyId), 1);

    engine->ExitPlayMode();
    EXPECT_EQ(engine->GetRuntimeContainer(), nullptr);
    EXPECT_EQ(engine->GetActiveContainer(), engine->GetEditorContainer());
    EXPECT_FALSE(b2World_IsValid(runtimeWorld));
    ExpectReleased(copiedProbes);
    ExpectReleased(runtimeProbes);
    EXPECT_TRUE(b2World_IsValid(editorWorld));
    EXPECT_TRUE(b2Body_IsValid(editorBodyId));
    EXPECT_EQ(editorRegistry->Find<Scene>(kEditorScene), editorScene);
    EXPECT_EQ(editorRegistry->Find<Scene>(kRuntimeScene), nullptr);
    for (const auto& probe : editorProbes) {
        EXPECT_FALSE(probe.lifetime.expired()) << probe.id;
    }

    editorScenes->UnloadSceneNow(kEditorScene);
    editorRegistry->FlushPendingShutdowns();
    for (const auto& probe : editorProbes) {
        EXPECT_EQ(editorRegistry->Find(probe.id), nullptr) << probe.id;
    }
    ExpectReleased(editorProbes);
    EXPECT_TRUE(b2World_IsValid(editorWorld));
    EXPECT_FALSE(b2Body_IsValid(editorBodyId));
}

TEST_F(SceneMemoryTest, ReleasesSceneResourcesAcrossRepeatedPlayCycles) {
    for (int cycle = 0; cycle < 3; ++cycle) {
        SCOPED_TRACE(cycle);
        ASSERT_NO_FATAL_FAILURE(RunCycle());
    }
}

}
